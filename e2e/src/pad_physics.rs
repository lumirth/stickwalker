//! Single canonical analog physics model for the StickS3 BPV10NF photodiode
//! and ESP32-S3 GPIO5 pad, shared by both full-firmware `esp32sim` E2E (`optics.rs`)
//! and the fast compiled verifier (`ir_verify`).

use std::sync::OnceLock;

pub const CYCLES_PER_US: u64 = 240;
pub const CYCLES_PER_BIT: f64 = 240_000_000.0 / 115_200.0;

pub const INFRARED_OBSERVATION_RECONFIGURE: u8 = 0x40;
pub const INFRARED_OBSERVATION_REARM: u8 = 0x80;
pub const INFRARED_ERROR_ACQUISITION_GAP: u8 = 0x04;

const CJ_LUT_MAX_V: f64 = 3.6;
const CJ_LUT_STEPS: usize = 512;
const CJ_LUT_INV_STEP: f64 = CJ_LUT_STEPS as f64 / CJ_LUT_MAX_V;
const SIN_LUT_N: usize = 256;

struct PhysicsLuts {
    cj_3v3: f64,
    cj: [f64; CJ_LUT_STEPS + 1],
    sin: [f64; SIN_LUT_N + 1],
}

fn luts() -> &'static PhysicsLuts {
    static LUTS: OnceLock<PhysicsLuts> = OnceLock::new();
    LUTS.get_or_init(|| {
        let mut cj = [0.0; CJ_LUT_STEPS + 1];
        for (i, slot) in cj.iter_mut().enumerate() {
            let v = (i as f64) * (CJ_LUT_MAX_V / CJ_LUT_STEPS as f64);
            *slot = 11.0 / (1.0 + v / 0.75).powf(0.42);
        }
        let mut sin = [0.0; SIN_LUT_N + 1];
        for (i, slot) in sin.iter_mut().enumerate() {
            *slot = ((i as f64) * std::f64::consts::TAU / SIN_LUT_N as f64).sin();
        }
        PhysicsLuts { cj_3v3: 11.0 / (1.0 + 3.3_f64 / 0.75).powf(0.42), cj, sin }
    })
}

/// Fast interpolated `sin(2*pi*turns)` matching `std::f64::sin` to < 1e-4.
#[inline(always)]
pub fn fast_sin_turns(turns: f64) -> f64 {
    let f = turns - turns.floor();
    let scaled = f * SIN_LUT_N as f64;
    let idx = (scaled as usize) & (SIN_LUT_N - 1);
    let frac = scaled - scaled.floor();
    let tbl = &luts().sin;
    tbl[idx] + (tbl[idx + 1] - tbl[idx]) * frac
}

/// BPV10NF reverse-bias junction capacitance + forward-bias diffusion capacitance (pF).
#[inline(always)]
pub fn cj_at(v: f64) -> f64 {
    let tbl = luts();
    if v >= 0.0 {
        if v < CJ_LUT_MAX_V {
            let scaled = v * CJ_LUT_INV_STEP;
            let idx = scaled as usize;
            let frac = scaled - idx as f64;
            tbl.cj[idx] + (tbl.cj[idx + 1] - tbl.cj[idx]) * frac
        } else {
            11.0 / (1.0 + v / 0.75).powf(0.42)
        }
    } else {
        11.0 + (-v / 0.48).min(1.0) * 20.0
    }
}

#[inline(always)]
pub fn cj_3v3() -> f64 {
    luts().cj_3v3
}

/// Physical GPIO5 + BPV10NF pad parameters.
#[derive(Clone, Copy, Debug)]
pub struct PadParams {
    pub capacitance_pf: f64,
    pub r_pd_kohm: f64,
    pub r_pu_kohm: f64,
    pub trip_v: f64,
    pub hyst_v: f64,
    pub vdd_v: f64,
    pub contact_ohm: f64,
    pub nmos_pulldown: bool,
    pub nonlinear_cap: bool,
    pub drive_cap: u8,
}

impl Default for PadParams {
    fn default() -> Self {
        Self {
            capacitance_pf: 19.0,
            r_pd_kohm: 45.0,
            r_pu_kohm: 45.0,
            trip_v: 1.55,
            hyst_v: 0.0,
            vdd_v: 3.3,
            contact_ohm: 45.0,
            nmos_pulldown: true,
            nonlinear_cap: true,
            drive_cap: 3,
        }
    }
}

impl PadParams {
    #[inline(always)]
    pub fn driver_ohm(&self) -> f64 {
        let r_drv = match self.drive_cap { 0 => 320.0, 1 => 140.0, 2 => 75.0, _ => 40.0 };
        r_drv + self.contact_ohm
    }

    #[inline(always)]
    pub fn effective_cap_pf(&self, v: f64) -> f64 {
        if self.nonlinear_cap {
            (self.capacitance_pf - cj_3v3() + cj_at(v)).max(5.0)
        } else {
            self.capacitance_pf.max(5.0)
        }
    }
}

/// Advance GPIO5 voltage while floating or internally pulled down for `dt_cycles`
/// under photocurrent `i_ph_ua` (in microamps).
#[inline]
pub fn step_pad_voltage(pad: &PadParams, voltage: f64, dt_cycles: f64, i_ph_ua: f64, pull: bool) -> f64 {
    let total_ns = dt_cycles * (1000.0 / CYCLES_PER_US as f64);
    if total_ns <= 0.0 {
        return voltage;
    }
    let v_sat = 1.8_f64;
    let i_sat_ua = 3300.0 / (pad.r_pd_kohm * 1.15);
    let step_ns = if pull { 10.0 } else { 40.0 };
    let steps = if total_ns <= step_ns * 1.1 { 1 } else { ((total_ns / step_ns).ceil() as usize).clamp(1, 256) };
    let dt_ns = total_ns / steps as f64;
    let mut v = voltage;
    for _ in 0..steps {
        let cap_pf = pad.effective_cap_pf(v);
        let i_pd_ua = if !pull || v <= 0.0 {
            0.0
        } else if pad.nmos_pulldown {
            if v >= v_sat { i_sat_ua } else { let r = v / v_sat; i_sat_ua * (2.0 * r - r * r) }
        } else {
            v * 1000.0 / pad.r_pd_kohm
        };
        v = (v - (i_ph_ua + i_pd_ua) * dt_ns / (cap_pf * 1000.0)).max(-0.48);
    }
    v
}

/// Advance GPIO5 voltage while actively driven HIGH or LOW through ESP32-S3
/// GPIO driver `R_ON` + CN2 contact resistance against active photocurrent.
#[inline]
pub fn recharge_pad_voltage(pad: &PadParams, voltage: f64, dt_cycles: f64, i_ph_ua: f64, vdd_now: f64, high: bool) -> f64 {
    let dt_ns = dt_cycles * (1000.0 / CYCLES_PER_US as f64);
    if dt_ns <= 0.0 {
        return voltage;
    }
    let r_drv = pad.driver_ohm();
    let v_eq = if high { (vdd_now - i_ph_ua * 1e-6 * r_drv).max(-0.48) } else { 0.0 };
    let cap_pf = if voltage <= 0.0 { (pad.capacitance_pf + 18.0).max(10.0) } else { pad.capacitance_pf.max(5.0) };
    let tau_ns = (r_drv * 1e-3 * cap_pf).max(0.5);
    v_eq + (voltage - v_eq) * (-dt_ns / tau_ns).exp()
}

/// Exact Shockley diode + contact resistance + Thevenin pad node solver via
/// 44-iteration monotonic bisection.
pub fn solve_diode_node_v(
    v_th: f64, r_th_k: f64, i_ph_ua: f64, r_contact_ohm: f64, vf_60ua: f64, nvt: f64, reversed: bool,
) -> f64 {
    let i_s_ua = 60.0 * (-vf_60ua / nvt).exp();
    let r_th = r_th_k * 1e3;
    let eval_ipin = |vj: f64| -> f64 {
        let dx = if reversed { (vj - vf_60ua) / nvt } else { (-vj - vf_60ua) / nvt };
        let i_d = if dx > 16.0 { 60.0 * 16.0_f64.exp() } else { 60.0 * dx.exp() - i_s_ua };
        if reversed { i_d - i_ph_ua } else { i_ph_ua - i_d }
    };
    let (mut lo, mut hi) = (-0.9_f64, 3.4_f64);
    for _ in 0..44 {
        let mid = 0.5 * (lo + hi);
        let i_pin = eval_ipin(mid);
        let v_pin = mid + i_pin * 1e-6 * r_contact_ohm;
        if (v_pin - v_th) / r_th * 1e6 + i_pin > 0.0 { hi = mid; } else { lo = mid; }
    }
    let vj = 0.5 * (lo + hi);
    vj + eval_ipin(vj) * 1e-6 * r_contact_ohm
}

/// Symmetric analytical noise bound for `bipolar_stress_noise_v`:
/// ripple `±5.5 mV` + broad `±1.5 mV` + bipolar PFM `±12 mV` + bipolar post-TX PFM `±15 mV` = `±34.0 mV`.
pub const STRESS_NOISE_BOUND_V: f64 = 0.0341;

/// Comparator/pad broadband noise + supply ripple + **bipolar** PFM and immediate post-TX boost spikes.
#[inline]
pub fn bipolar_stress_noise_v(cycle: u64, stress_seed: u32, last_tx_end: Option<u64>) -> f64 {
    if stress_seed == 0 {
        return 0.0;
    }
    let t = cycle as f64 / 240_000_000.0;
    let phase = f64::from(stress_seed);
    let ripple = 0.0055
        * (0.5 * (t * std::f64::consts::TAU * 1_500_000.0 + phase).sin()
            + 0.35 * (t * std::f64::consts::TAU * 37_000.0 + phase * 1.7).sin()
            + 0.15 * (t * std::f64::consts::TAU * 120.0 + phase * 2.3).sin());
    let h = cycle.wrapping_mul(0x9e37_79b9_7f4a_7c15).wrapping_add(u64::from(stress_seed));
    let h = (h ^ (h >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
    let broad = ((h >> 48) as f64 / 32768.0 - 1.0) * 0.0015;
    let pfm_shifted = cycle.wrapping_add(u64::from(stress_seed) * 19);
    let pfm = if pfm_shifted % 48_000 < 80 {
        if (((pfm_shifted / 48_000) ^ u64::from(stress_seed)) & 1) == 0 { -0.012 } else { 0.012 }
    } else {
        0.0
    };
    let post_tx_pfm = if let Some(tx_end) = last_tx_end {
        if cycle.saturating_sub(tx_end) <= 8_000 * CYCLES_PER_US && (cycle % 4_800) < 160 {
            if (((cycle / 4_800) ^ u64::from(stress_seed)) & 1) == 0 { -0.015 } else { 0.015 }
        } else {
            0.0
        }
    } else {
        0.0
    };
    ripple + broad + pfm + post_tx_pfm
}

/* =========================================================================
 * C ABI structs matching main/infrared/{infrared_decoder,infrared_calibration,diode}.h
 * ========================================================================= */

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct InfraredObservation {
    pub end_cycle: u32,
    pub duration: u16,
    pub flags: u8,
    pub sample_gap_cycles: u8,
    pub floating_blocks: u16,
    pub floating_cycles: u16,
}

impl InfraredObservation {
    /// Pulled-equivalent duration with floating-phase stall jitter removed
    /// (matches the legacy `signal_duration` diagnostic formula).
    #[inline]
    pub fn normalized_duration(&self) -> u16 {
        if self.floating_cycles != 0 {
            let flt_reads_cyc = (u32::from(self.floating_blocks) * 18).saturating_sub(1) * 2;
            (i32::from(self.duration) - i32::from(self.floating_cycles) + flt_reads_cyc as i32)
                .clamp(1, 65535) as u16
        } else {
            self.duration
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct InfraredDecodedByte {
    pub completed_cycle: u32,
    pub value: u8,
    pub errors: u8,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct InfraredCalibration {
    pub floating_blocks: u32,
    pub settled_batches: u32,
    pub steps: u8,
    pub probe_batches: u8,
    pub settled_blocks: u32,
    pub probe_dur: [u16; 16],
    pub probe_flt: [u16; 16],
    pub probe_median_dur: u16,
    pub probe_median_flt: u16,
    pub dark_streak: u32,
    pub dark_longest: u32,
    pub bright_streak: u32,
    pub bright_longest: u32,
    pub deadzone_streak: u32,
    pub ready: bool,
}

impl InfraredCalibration {
    pub fn new(initial_float_blocks: u32) -> Self {
        Self {
            floating_blocks: initial_float_blocks,
            settled_batches: 0, steps: 0, probe_batches: 0, settled_blocks: 0,
            probe_dur: [0; 16], probe_flt: [0; 16], probe_median_dur: 0, probe_median_flt: 0,
            dark_streak: 0, dark_longest: 0, bright_streak: 0, bright_longest: 0,
            deadzone_streak: 0, ready: false,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DiodeBiasWindow {
    pub up: i32,
    pub both: i32,
    pub down: i32,
}

/* =========================================================================
 * Unified Fast Silicon Sampler (Profile A + Profile B Sealed Holdout)
 * ========================================================================= */

#[derive(Clone, Copy, Debug)]
pub struct ScaledPulse {
    pub on: f64,
    pub off: f64,
    pub peak_ua: f64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PayloadMode {
    Prng = 0,
    Byte0x55 = 1, // Wire 0xFF (start bit only)
    Byte0xAA = 2, // Wire 0x00 (9 flashes/byte)
    Alt = 3,
    Probe = 4,
    All256 = 5,
}

/// Structurally distinct physical interference models reserved exclusively for
/// the sealed Profile B Holdout and 10-second quiet FAR verifier.
#[derive(Clone, Copy, Debug, Default)]
pub enum HoldoutInterferer {
    #[default]
    None,
    TriacDimmer { hz: f64, cut_frac: f64, peak_ua: f64 },
    Remote56k25 { amp_ua: f64, burst_start: f64 },
    RemoteRc5 { amp_ua: f64, burst_start: f64 },
    RemoteSonySirc { amp_ua: f64, burst_start: f64 },
}

#[derive(Clone)]
pub struct SiliconChannel {
    pub pad: PadParams,
    pub ambient: f64,
    pub startup_ambient: f64,
    pub use_startup_ambient: bool,
    pub mid_packet_step: bool,
    pub signal: f64,
    pub bit: f64,
    pub width: f64,
    pub pulse_edge_cycles: f64,
    pub edge_jitter_cycles: f64,
    pub inter_byte_gap_us: f64,
    pub ambient_grace_ms: f64,
    pub lull_ms: f64,
    pub tail1: f64,
    pub tau1: f64,
    pub tail2: f64,
    pub tau2: f64,
    pub power_law_tail_share: f64,
    pub power_law_tail_tau: f64,
    pub shift: f64,
    pub shift_cycles: f64,
    pub shift_start: f64,
    pub pwm_hz: f64,
    pub pwm_ua: f64,
    pub pwm_duty: f64,
    pub ripple_v: f64,
    pub poll_noise_rms: f64,
    pub poll_noise_rho: f64,
    pub pink_noise_rms: f64,
    pub cfl_hz: f64,
    pub cfl_pp_ua: f64,
    pub tv_remote_ua: f64,
    pub tv_burst_start: f64,
    pub faceid_ua: f64,
    pub pfm_spike_v: f64,
    pub post_tx_pfm_v: f64,
    pub poisson_pfm_v: f64,
    pub poisson_pfm_rate_hz: f64,
    pub post_tx_droop_v: f64,
    pub post_tx_droop_us: f64,
    pub tx_end_cycle: f64,
    pub hum_60hz_ua: f64,
    pub flicker_hz: f64,
    pub flicker_pp_ua: f64,
    pub battery_droop: f64,
    pub self_tx_ua: f64,
    pub self_tx_gap_us: f64,
    pub immediate_rearm_sample: i32,
    pub payload_mode: PayloadMode,
    pub min_recovery_rx: u32,
    pub hand_ramp: bool,
    pub startup_probe: bool,
    pub wrap_ccount: bool,
    pub check_no_false_only: bool,
    pub bursty_stalls: bool,
    pub no_cal_stalls: bool,
    pub recharge_unfenced: bool,
    pub min_gap_cycles: u8,
    pub holdout: HoldoutInterferer,

    // Live simulation state
    pub cal_phase: bool,
    pub lull_phase: bool,
    pub traffic_start: f64,
    pub seed: u32,
    pub burst_seed: u32,
    pub now: f64,
    pub last_v: f64,
    pub ar1_noise: f64,
    pub gauss_spare: Option<f64>,
    pub pink_octaves: [f64; 6],
    pub pink_step: u32,
    pub poisson_next_cycle: f64,
    pub poisson_spike_until: f64,
    pub poisson_spike_sign: f64,
    pub pulses: Vec<ScaledPulse>,
    pub cursor: usize,
}

impl Default for SiliconChannel {
    fn default() -> Self {
        Self {
            pad: PadParams { contact_ohm: 0.0, ..PadParams::default() },
            ambient: 1.5, startup_ambient: 1.5, use_startup_ambient: false, mid_packet_step: false,
            signal: 28.5, bit: 2083.0, width: 390.0, pulse_edge_cycles: 0.0,
            edge_jitter_cycles: 24.0, inter_byte_gap_us: 0.0, ambient_grace_ms: 8.0, lull_ms: 0.0,
            tail1: 0.0, tau1: 0.0, tail2: 0.0, tau2: 0.0,
            power_law_tail_share: 0.0, power_law_tail_tau: 0.0,
            shift: 0.0, shift_cycles: 0.0, shift_start: 0.0,
            pwm_hz: 0.0, pwm_ua: 0.0, pwm_duty: 0.5,
            ripple_v: 0.0, poll_noise_rms: 0.0, poll_noise_rho: 0.0, pink_noise_rms: 0.0,
            cfl_hz: 0.0, cfl_pp_ua: 0.0, tv_remote_ua: 0.0, tv_burst_start: 0.0, faceid_ua: 0.0,
            pfm_spike_v: 0.0, post_tx_pfm_v: 0.0, poisson_pfm_v: 0.0, poisson_pfm_rate_hz: 0.0,
            post_tx_droop_v: 0.0, post_tx_droop_us: 0.0, tx_end_cycle: 0.0,
            hum_60hz_ua: 0.0, flicker_hz: 0.0, flicker_pp_ua: 0.0, battery_droop: 0.0,
            self_tx_ua: 0.0, self_tx_gap_us: 0.0, immediate_rearm_sample: -1,
            payload_mode: PayloadMode::Prng, min_recovery_rx: 0,
            hand_ramp: false, startup_probe: false, wrap_ccount: false, check_no_false_only: false,
            bursty_stalls: true, no_cal_stalls: false, recharge_unfenced: false,
            min_gap_cycles: 3, holdout: HoldoutInterferer::None,
            cal_phase: false, lull_phase: false, traffic_start: 1e18,
            seed: 0x1234_5678, burst_seed: 0x51a3_9c7d, now: 10_000.0, last_v: 3.3,
            ar1_noise: 0.0, gauss_spare: None, pink_octaves: [0.0; 6], pink_step: 0,
            poisson_next_cycle: 0.0, poisson_spike_until: 0.0, poisson_spike_sign: -1.0,
            pulses: Vec::new(), cursor: 0,
        }
    }
}

impl SiliconChannel {
    #[inline(always)]
    pub fn rng_u32(&mut self) -> u32 {
        let mut x = if self.seed != 0 { self.seed } else { 0x9e37_79b9 };
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        self.seed = x;
        x
    }

    #[inline(always)]
    pub fn rng_f64(&mut self) -> f64 {
        (self.rng_u32() as f64) * (1.0 / 4_294_967_296.0)
    }

    /// True unbounded Box-Muller N(0, 1) Gaussian sample (no ±3σ clipping, so
    /// 4σ–6σ thermal/comparator tails appear honestly over 10 s FAR runs).
    #[inline(always)]
    pub fn rng_gauss(&mut self) -> f64 {
        if let Some(z) = self.gauss_spare.take() {
            return z;
        }
        let u1 = self.rng_f64().max(1e-12);
        let u2 = self.rng_f64();
        let r = (-2.0 * u1.ln()).sqrt();
        let theta = std::f64::consts::TAU * u2;
        self.gauss_spare = Some(r * theta.sin());
        r * theta.cos()
    }

    #[inline(always)]
    fn next_pink_sample(&mut self) -> f64 {
        let step = self.pink_step.wrapping_add(1);
        self.pink_step = step;
        let tz = step.trailing_zeros().min(5) as usize;
        self.pink_octaves[tz] = self.rng_gauss();
        self.pink_octaves.iter().sum::<f64>() * (1.0 / 6.0_f64.sqrt())
    }

    #[inline(always)]
    pub fn vdd_at(&self, t: f64) -> f64 {
        let base = if self.pad.vdd_v > 0.0 { self.pad.vdd_v } else { 3.3 };
        if self.post_tx_droop_v > 0.0 && self.tx_end_cycle > 0.0 && t >= self.tx_end_cycle {
            let dt_us = (t - self.tx_end_cycle) * (1.0 / 240.0);
            let tau = if self.post_tx_droop_us > 0.0 { self.post_tx_droop_us } else { 500.0 };
            if dt_us < tau * 8.0 {
                return base - self.post_tx_droop_v * (-dt_us / tau).exp();
            }
        }
        base
    }

    #[inline]
    pub fn current_at(&mut self, t: f64) -> f64 {
        let mut amb = if self.use_startup_ambient {
            if self.mid_packet_step {
                let step_t = self.traffic_start + 32.0 * 10.0 * self.bit;
                if self.cal_phase || t < step_t { self.startup_ambient } else { self.ambient }
            } else if self.cal_phase {
                self.startup_ambient
            } else {
                self.ambient
            }
        } else {
            self.ambient
        };

        if self.hand_ramp {
            amb += 0.4 * (1.0 + fast_sin_turns(t * (120.0 / 240_000_000.0)));
        }
        if self.flicker_pp_ua > 0.0 {
            let hz = if self.flicker_hz > 0.0 { self.flicker_hz } else { 120.0 };
            amb += 0.5 * self.flicker_pp_ua * fast_sin_turns(t * (hz / 240_000_000.0));
        }
        if self.hum_60hz_ua > 0.0 {
            amb += self.hum_60hz_ua * (0.5 + 0.5 * fast_sin_turns(t * (60.0 / 240_000_000.0)));
        }
        if self.shift_cycles > 0.0 && t > self.shift_start {
            amb *= 1.0 + self.shift * ((t - self.shift_start) / self.shift_cycles).min(1.0);
        }
        if self.pwm_hz > 0.0 && self.pwm_ua > 0.0 {
            let phase = t * (self.pwm_hz / 240_000_000.0);
            let duty = if self.pwm_duty > 0.0 { self.pwm_duty } else { 0.5 };
            if (phase - phase.floor()) < duty {
                amb += self.pwm_ua;
            }
        }
        if self.cfl_hz > 0.0 && self.cfl_pp_ua > 0.0 {
            amb += 0.5 * self.cfl_pp_ua * (1.0 + fast_sin_turns(t * (self.cfl_hz / 240_000_000.0)));
        }
        if !self.cal_phase && self.tv_remote_ua > 0.0 && self.tv_burst_start > 0.0 && t >= self.tv_burst_start {
            let dt = t - self.tv_burst_start;
            let in_mark = dt < 2_160_000.0
                || ((3_240_000.0..5_400_000.0).contains(&dt) && ((dt - 3_240_000.0) % 270_000.0) < 135_000.0);
            if in_mark && (dt % 6_316.0) < 3_158.0 {
                amb += self.tv_remote_ua;
            }
        }
        if !self.cal_phase && self.faceid_ua > 0.0 && ((t as u64) % 4_000_000) < 144_000 {
            amb += self.faceid_ua;
        }

        // Profile B Sealed Unseen-Waveform Holdout interferers (remotes gated by !cal_phase & burst_start > 0).
        match self.holdout {
            HoldoutInterferer::None => {}
            HoldoutInterferer::TriacDimmer { hz, cut_frac, peak_ua } => {
                let half_turns = t * (2.0 * hz / 240_000_000.0);
                let u = half_turns - half_turns.floor();
                if u >= cut_frac {
                    amb += peak_ua * fast_sin_turns(0.5 * u);
                }
            }
            HoldoutInterferer::Remote56k25 { amp_ua, burst_start }
                if !self.cal_phase && burst_start > 0.0 && t >= burst_start =>
            {
                let dt = t - burst_start;
                let in_mark = dt < 1_000_000.0
                    || ((1_500_000.0..4_320_000.0).contains(&dt) && ((dt - 1_500_000.0) % 400_000.0) < 120_000.0);
                if in_mark && (dt % 4_286.0) < 1_071.0 {
                    amb += amp_ua;
                }
            }
            HoldoutInterferer::RemoteRc5 { amp_ua, burst_start }
                if !self.cal_phase && burst_start > 0.0 && t >= burst_start =>
            {
                let dt = t - burst_start;
                if dt < 14.0 * 426_720.0 {
                    let bit_val = (0x35a5u32 >> (((dt / 426_720.0) as u32) & 15)) & 1;
                    let in_mark = (bit_val == 1) == ((dt % 426_720.0) >= 213_360.0);
                    if in_mark && (dt % 6_667.0) < 1_667.0 {
                        amb += amp_ua;
                    }
                }
            }
            HoldoutInterferer::RemoteSonySirc { amp_ua, burst_start }
                if !self.cal_phase && burst_start > 0.0 && t >= burst_start =>
            {
                let dt = t - burst_start;
                let in_mark = if dt < 576_000.0 {
                    true
                } else if dt < 720_000.0 {
                    false
                } else if dt < 4_600_000.0 {
                    let d2 = dt - 720_000.0;
                    let slot = (d2 / 360_000.0) as u32;
                    (d2 % 360_000.0) < if (slot & 1) == 0 { 288_000.0 } else { 144_000.0 }
                } else {
                    false
                };
                if in_mark && (dt % 6_000.0) < 2_000.0 {
                    amb += amp_ua;
                }
            }
            _ => {}
        }

        if amb < 0.02 {
            amb = 0.02;
        }

        while self.cursor < self.pulses.len() && self.pulses[self.cursor].off <= t {
            self.cursor += 1;
        }
        let mut light = 0.0;
        let mut i = self.cursor;
        while i < self.pulses.len() && self.pulses[i].on <= t {
            let p = self.pulses[i];
            if t < p.off {
                let mut amp = p.peak_ua;
                if self.pulse_edge_cycles > 0.0 {
                    let edge = (t - p.on).min(p.off - t);
                    if edge < self.pulse_edge_cycles {
                        amp *= edge / self.pulse_edge_cycles;
                    }
                }
                light += amp;
            }
            i += 1;
        }
        // Superpose recovery tails across up to the 6 most recent completed pulses
        // (accurately captures 0xAA 9-flash tail pile-up and t^(-1/2) diffusion accumulation).
        if self.cursor > 0 && (self.tail1 > 0.0 || self.tail2 > 0.0 || self.power_law_tail_share > 0.0) {
            let start = self.cursor.saturating_sub(6);
            for prev in &self.pulses[start..self.cursor] {
                let dt = t - prev.off;
                if dt < 0.0 {
                    continue;
                }
                if self.tail1 > 0.0 && self.tau1 > 0.0 && dt < self.tau1 * 10.0 {
                    light += prev.peak_ua * self.tail1 * (-dt / self.tau1).exp();
                }
                if self.tail2 > 0.0 && self.tau2 > 0.0 && dt < self.tau2 * 10.0 {
                    light += prev.peak_ua * self.tail2 * (-dt / self.tau2).exp();
                }
                if self.power_law_tail_share > 0.0
                    && self.power_law_tail_tau > 0.0
                    && dt < self.power_law_tail_tau * 80.0
                {
                    light += prev.peak_ua
                        * self.power_law_tail_share
                        * (1.0 + dt / self.power_law_tail_tau).powf(-0.5);
                }
            }
        }
        amb + light
    }

    #[inline]
    fn poll_noise_v(&mut self, t: f64) -> f64 {
        let mut nv = 0.0;
        if self.ripple_v > 0.0 {
            nv += self.ripple_v * fast_sin_turns(t * (27_300.0 / 240_000_000.0));
        }
        if self.poll_noise_rms > 0.0 {
            let g = self.rng_gauss();
            if self.poll_noise_rho > 0.0 {
                let rho = self.poll_noise_rho.min(0.95);
                self.ar1_noise = rho * self.ar1_noise + (1.0 - rho * rho).sqrt() * g;
                nv += self.ar1_noise * self.poll_noise_rms;
            } else {
                nv += g * self.poll_noise_rms;
            }
        }
        if self.pink_noise_rms > 0.0 {
            nv += self.next_pink_sample() * self.pink_noise_rms;
        }
        if !self.lull_phase {
            if self.pfm_spike_v > 0.0 {
                let pt = t as u64;
                if (pt % 4_695) < 120 {
                    let sign = if (((pt / 4_695) ^ u64::from(self.burst_seed & 1)) & 1) == 0 { -1.0 } else { 1.0 };
                    nv += sign * self.pfm_spike_v;
                }
            }
            if self.post_tx_pfm_v > 0.0 && self.tx_end_cycle > 0.0 && t >= self.tx_end_cycle
                && (t - self.tx_end_cycle) <= 8_000.0 * 240.0
            {
                let pt = t as u64;
                if (pt % 4_800) < 160 {
                    let sign = if ((pt / 4_800) & 1) == 0 { -1.0 } else { 1.0 };
                    nv += sign * self.post_tx_pfm_v;
                }
            }
            if self.poisson_pfm_v > 0.0 && self.poisson_pfm_rate_hz > 0.0 {
                let mean_cyc = 240_000_000.0 / self.poisson_pfm_rate_hz;
                if self.poisson_next_cycle <= 0.0 {
                    self.poisson_next_cycle = t - mean_cyc * self.rng_f64().max(1e-6).ln();
                }
                while t >= self.poisson_next_cycle {
                    let burst_start = self.poisson_next_cycle;
                    self.poisson_spike_until = burst_start + 120.0;
                    self.poisson_spike_sign = if (self.rng_u32() & 1) == 0 { -1.0 } else { 1.0 };
                    self.poisson_next_cycle = burst_start - mean_cyc * self.rng_f64().max(1e-6).ln();
                }
                if t < self.poisson_spike_until {
                    nv += self.poisson_spike_sign * self.poisson_pfm_v;
                }
            }
        }
        nv
    }

    #[inline]
    fn bus_stall(&mut self, t: f64) -> f64 {
        if !self.bursty_stalls || (self.cal_phase && self.no_cal_stalls) {
            return 0.0;
        }
        let burst_slot = ((t as u64) / 600_000) ^ u64::from(self.burst_seed & 0xff);
        if burst_slot.is_multiple_of(7) && !self.rng_u32().is_multiple_of(3) {
            return 4.0 + (self.rng_u32() % 25) as f64;
        }
        if (self.rng_u32() & 127) < 3 {
            return 4.0 + (self.rng_u32() % 27) as f64;
        }
        0.0
    }

    /// Per-iteration contention stall inside the `.iram1` `ee.get_gpio_in` loop.
    /// Real `infrared_measure.S` accumulates every loop stall into
    /// `sample_gap_cycles = min_gap + sum(stalls)`. StickS3 captures show
    /// 83–99.6% clean `gap=3` and ~14% mild `gap=4..8` normally
    /// (`gpio5-stick-peer.bin`, `gpio5-ds-close-range.bin`), plus bursty CPU0
    /// bus-load episodes accumulating `gap=18..23` and `flt` spread ~27 cyc
    /// while shifting crossing `p` by only +2..+4 cyc per poll
    /// (`gpio5-timed-bus-load.bin`), never a single 25-cycle poll blackout.
    #[inline]
    fn in_bus_burst(&mut self, t: f64) -> bool {
        if !self.bursty_stalls || (self.cal_phase && self.no_cal_stalls) {
            return false;
        }
        let burst_slot = ((t as u64) / 600_000) ^ u64::from(self.burst_seed & 0xff);
        burst_slot.is_multiple_of(7) && (self.rng_u32() & 3) == 0
    }

    #[inline]
    fn poll_iter_stall(&mut self, burst: bool, burst_mask: u32, acc: u32) -> u32 {
        if !self.bursty_stalls || (self.cal_phase && self.no_cal_stalls) || acc >= 22 {
            return 0;
        }
        let s = if burst {
            if (self.rng_u32() & burst_mask) == 0 {
                1 + (self.rng_u32() % 3)
            } else {
                0
            }
        } else if (self.rng_u32() & 2047) == 0 {
            1 + (self.rng_u32() % 3)
        } else {
            0
        };
        s.min(22 - acc)
    }

    /// Faithfully simulate one `infrared_measure.S` sample on unified `pad_physics`.
    pub fn fast_measure_silicon(
        &mut self,
        floating_blocks: u32,
        min_sample_cycles: u32,
        measurement_blocks: u32,
    ) -> InfraredObservation {
        let recharge_start = self.now;
        let prep_stall = self.bus_stall(recharge_start);
        let release = ((recharge_start + 14.0 + prep_stall) / 3.0).ceil() * 3.0;
        let vdd_now = self.vdd_at(release);

        let recharge_cyc = if self.recharge_unfenced && prep_stall >= 8.0 {
            6.0
        } else {
            (release - recharge_start).max(24.0)
        };
        let i_rech = self.current_at(recharge_start);
        let mut v = recharge_pad_voltage(&self.pad, self.last_v, recharge_cyc, i_rech, vdd_now, true);

        // Ratiometric CMOS input trip threshold scales with live VDD minus half hysteresis.
        let trip_eff = (self.pad.trip_v * (vdd_now / 3.3) - 0.5 * self.pad.hyst_v).max(0.4);
        let mut t = release;
        let min_gap = u32::from(self.min_gap_cycles.max(2));
        let mut crossed = false;
        let mut crossed_floating = false;
        let mut flt_cycles: u16 = 0;
        let mut gap: u32 = min_gap;

        if floating_blocks > 0 {
            let n_flt = floating_blocks * 18 - 1;
            t += 6.0;
            let i_cur = self.current_at(t);
            v = step_pad_voltage(&self.pad, v, 6.0, i_cur, false);
            if v + self.poll_noise_v(t) <= trip_eff {
                crossed = true;
                crossed_floating = true;
                gap = (t - recharge_start).round().max(12.0) as u32;
            }
            if !crossed {
                let burst = self.in_bus_burst(t);
                let mut flt_stall = 0u32;
                for _ in 0..n_flt {
                    let stall = self.poll_iter_stall(burst, 31, flt_stall);
                    flt_stall += stall;
                    let dt = 2.0 + f64::from(stall);
                    t += dt;
                    let i_c = self.current_at(t);
                    v = step_pad_voltage(&self.pad, v, dt, i_c, false);
                    if v + self.poll_noise_v(t) <= trip_eff {
                        crossed = true;
                        crossed_floating = true;
                        gap = min_gap + flt_stall;
                        break;
                    }
                }
            }
            if !crossed {
                let prev_t = t;
                let pull_on = ((t + 18.0 + self.bus_stall(t)) / 3.0).ceil() * 3.0;
                let mut cur = prev_t;
                while cur < pull_on {
                    let nxt = (cur + 4.0).min(pull_on);
                    let i_c = self.current_at(0.5 * (cur + nxt));
                    v = step_pad_voltage(&self.pad, v, nxt - cur, i_c, false);
                    cur = nxt;
                }
                t = pull_on;
                flt_cycles = ((t - release).round() as i64).clamp(0, 65535) as u16;
                t += 6.0;
                let i_c = self.current_at(t);
                v = step_pad_voltage(&self.pad, v, 6.0, i_c, true);
                if v + self.poll_noise_v(t) <= trip_eff {
                    crossed = true;
                    gap = (t - prev_t).round().max(f64::from(min_gap)) as u32;
                }
            }
        } else {
            t += 6.0;
            let i_c = self.current_at(t);
            v = step_pad_voltage(&self.pad, v, 6.0, i_c, true);
            if v + self.poll_noise_v(t) <= trip_eff {
                crossed = true;
                gap = (t - recharge_start).round().max(12.0) as u32;
            }
        }

        let mut flags: u8 = 0;
        if !crossed {
            // Exact firmware budget: (INFRARED_MEASUREMENT_BLOCKS - floating_blocks) * 18 - 3.
            let n_pull = (measurement_blocks.saturating_sub(floating_blocks) * 18).saturating_sub(3);
            let burst = self.in_bus_burst(t);
            let mut pull_stall = 0u32;
            for _ in 0..n_pull {
                let stall = self.poll_iter_stall(burst, 7, pull_stall);
                pull_stall += stall;
                let dt = 2.0 + f64::from(stall);
                t += dt;
                let i_c = self.current_at(t);
                v = step_pad_voltage(&self.pad, v, dt, i_c, true);
                if v + self.poll_noise_v(t) <= trip_eff {
                    crossed = true;
                    gap = min_gap + pull_stall;
                    break;
                }
            }
            if !crossed {
                flags |= INFRARED_ERROR_ACQUISITION_GAP;
                gap = 0;
            }
        }

        let end_t = t + 4.0;
        let dur = ((end_t - release).round() as i64).clamp(1, 65535) as u16;
        let flt_out = if crossed_floating { 0 } else { flt_cycles };
        if gap > 255 {
            flags |= INFRARED_ERROR_ACQUISITION_GAP;
            gap = 0;
        }
        self.last_v = v;
        let overhead = 64.0 + self.bus_stall(end_t);
        self.now = (release + f64::from(min_sample_cycles)).max(end_t + overhead);

        InfraredObservation {
            end_cycle: (end_t.round() as i64) as u32,
            duration: dur,
            flags,
            sample_gap_cycles: gap as u8,
            floating_blocks: floating_blocks as u16,
            floating_cycles: flt_out,
        }
    }
}
