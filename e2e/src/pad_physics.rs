//! Single canonical analog physics model for the StickS3 BPV10NF photodiode
//! and ESP32-S3 GPIO5 pad, shared by both full-firmware `esp32sim` E2E (`optics.rs`)
//! and the fast compiled verifier (`ir_verify`).

use std::sync::OnceLock;

pub const CYCLES_PER_US: u64 = 240;
pub const CYCLES_PER_BIT: f64 = 240_000_000.0 / 115_200.0;
/// The timing skeleton of one `infrared_measure.S` sample, shared by both pad solvers.
/// Cycles from the start of the recharge to the posted release write, before APB alignment.
const SAMPLER_RELEASE_LEAD: f64 = 14.0;
/// The shortest recharge the fenced release sequence allows.
const SAMPLER_MIN_RECHARGE: f64 = 24.0;
/// From the last floating read to the pull-down write landing, before APB alignment.
const SAMPLER_PULL_LEAD: f64 = 16.0;
/// The first read after a phase change.
const SAMPLER_FIRST_READ: f64 = 6.0;
/// A crossing at the first floating read, counted on the assembly (LOCKSTEP_PATHS):
/// its gap runs from the stamp before the release write, so it exceeds the trip's
/// duration by this (the release write's posting, less the sampler's 4);
const SAMPLER_FIRST_READ_GAP: u32 = 3;
/// and its branch to the recharge is this much shorter than a polling loop's.
const SAMPLER_FIRST_READ_SAVING: f64 = 7.0;
/// The read right after the pull-down write lands, and the polling loop's first
/// read after it.
const SAMPLER_PULL_READ: f64 = 1.0;
/// The floating read after the polling loop ends, just before the pull-down write.
const SAMPLER_FINAL_FLOAT_READ: f64 = 10.0;
const SAMPLER_PULL_REENTRY: f64 = 6.0;
/// From the crossing read to the end of the crossing branch.
const SAMPLER_CROSSING_TAIL: f64 = 4.0;
/// From there to the release sequence: the recharge and pull writes, storing the
/// observation, and waiting for the pin to read high. The sampler fences on the pin
/// rather than with APB read-backs, which kept the pad blind about 57 cycles longer
/// (a 693-cycle dark-room period on silicon, against about 640 now). Twelve of
/// these cycles are the merge bookkeeping every reading pays (infrared_measure.S).
/// Counted on the assembly (LOCKSTEP_PATHS below): 82 cycles from the crossing's
/// stamp to the next release's, which this, SAMPLER_RELEASE_LEAD and the APB's
/// alignment make up.
const SAMPLER_OVERHEAD: f64 = 67.0;
/// The merging paths of infrared_measure.S, counted on the assembly in the emulator
/// (ir_verify LOCKSTEP_PATHS=1 --lockstep-only: cycles from a trip's crossing to the
/// next release). A trip that closes its reading unmerged takes 82 (SAMPLER_OVERHEAD); one that goes on to merge 95; a merged trip that merges again 127, and one
/// that closes the reading 136. So:
/// the merge decision's full path, for a floating trip short enough to merge (a longer
/// one leaves early, within SAMPLER_OVERHEAD);
const SAMPLER_MERGE_DECISION: f64 = 22.0;
/// folding a merged trip into the open reading;
const SAMPLER_MERGE_FOLD: f64 = 32.0;
/// and the close that a merge skips: the next slot and the minimum-period check.
const SAMPLER_CLOSE: f64 = 9.0;
/// infrared_timing.h's INFRARED_MERGE_LEAD_CYCLES.
const SAMPLER_MERGE_LEAD: u32 = 16;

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

/// The noise regime of [`bipolar_stress_noise_v`] at `cycle`: an amplitude bound that
/// holds for every cycle from `cycle` up to (not including) the returned end cycle. The
/// PFM and post-TX spikes follow fixed schedules, so outside them only ripple and
/// broadband noise (≤ 7 mV) apply; with no stress seed the noise is exactly zero.
pub fn stress_noise_regime(cycle: u64, stress_seed: u32, last_tx_end: Option<u64>) -> (f64, u64) {
    if stress_seed == 0 {
        return (0.0, u64::MAX);
    }
    let mut bound = 0.0055 + 0.0015 + 1e-4;
    let phase = cycle.wrapping_add(u64::from(stress_seed) * 19) % 48_000;
    let mut end = if phase < 80 {
        bound += 0.012;
        cycle + (80 - phase)
    } else {
        cycle + (48_000 - phase)
    };
    if let Some(tx_end) = last_tx_end {
        let window_end = tx_end + 8_000 * CYCLES_PER_US + 1;
        if cycle < window_end {
            let p = cycle % 4_800;
            if p < 160 {
                bound += 0.015;
                end = end.min(cycle + (160 - p));
            } else {
                end = end.min(cycle + (4_800 - p));
            }
            end = end.min(window_end);
        }
    }
    (bound, end.max(cycle + 1))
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
    /// With `use_startup_ambient`: after calibration the ambient moves from
    /// `startup_ambient` to `ambient` geometrically over this many cycles
    /// (0: at once).
    pub ramp_cycles: f64,
    pub ramp_start: f64,
    /// A peer coming closer: the packet's first byte arrives at this signal and
    /// each later one brighter, up to `signal` (0: off).
    pub approach_from_ua: f64,
    /// Only bytes from this index on must decode (an approach's bytes under the
    /// signal floor are not asked for); earlier ones may be lost or wrong.
    pub required_from_byte: usize,
    /// A trip the merging sampler ended a reading on but could not merge: it
    /// crossed pulled or carried a flag. Delivered as the next reading.
    pub merge_pending: Option<InfraredObservation>,
    /// The slot the sampler fills next in its batch of FIRMWARE_CAPTURE_BATCH.
    pub batch_slot: u32,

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
            ramp_cycles: 0.0, ramp_start: 0.0, approach_from_ua: 0.0, required_from_byte: 0,
            merge_pending: None, batch_slot: 0,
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

    /// Photocurrent at `t`, advancing the pulse cursor. Callers move forward in time.
    #[inline]
    pub fn current_at(&mut self, t: f64) -> f64 {
        while self.cursor < self.pulses.len() && self.pulses[self.cursor].off <= t {
            self.cursor += 1;
        }
        self.current_from(t, self.cursor)
    }

    /// Photocurrent at `t >= ` the last `current_at` time, leaving the cursor alone.
    #[inline]
    fn current_peek(&self, t: f64) -> f64 {
        let mut cursor = self.cursor;
        while cursor < self.pulses.len() && self.pulses[cursor].off <= t {
            cursor += 1;
        }
        self.current_from(t, cursor)
    }

    /// The next pulse discontinuity (start, end, or edge-ramp corner) strictly after `a`.
    fn next_light_edge(&self, a: f64) -> f64 {
        let ramp = self.pulse_edge_cycles.max(0.0);
        let mut best = f64::INFINITY;
        for p in &self.pulses[self.cursor..] {
            if p.on > best {
                break;
            }
            for x in [p.on, p.on + ramp, p.off - ramp, p.off] {
                if x > a && x < best {
                    best = x;
                }
            }
        }
        best
    }

    #[inline]
    fn current_from(&self, t: f64, cursor: usize) -> f64 {
        let mut amb = if self.use_startup_ambient {
            if self.mid_packet_step {
                let step_t = self.traffic_start + 32.0 * 10.0 * self.bit;
                if self.cal_phase || t < step_t { self.startup_ambient } else { self.ambient }
            } else if self.cal_phase {
                self.startup_ambient
            } else if self.ramp_cycles > 0.0 {
                let frac = ((t - self.ramp_start) / self.ramp_cycles).clamp(0.0, 1.0);
                self.startup_ambient * (self.ambient / self.startup_ambient).powf(frac)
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

        let mut light = 0.0;
        let mut i = cursor;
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
        if cursor > 0 && (self.tail1 > 0.0 || self.tail2 > 0.0 || self.power_law_tail_share > 0.0) {
            let start = cursor.saturating_sub(6);
            for prev in &self.pulses[start..cursor] {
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

    /// One reference step of `dt` cycles from `t0`, split at light edges and charged at
    /// each piece's midpoint current, so a pulse edge inside a read is integrated exactly.
    fn step_split(&mut self, v: f64, t0: f64, dt: f64, pull: bool) -> f64 {
        let (mut v, mut a, end) = (v, t0, t0 + dt);
        while a < end {
            let b = self.next_light_edge(a).min(end);
            let i = self.current_at(0.5 * (a + b));
            v = step_pad_voltage(&self.pad, v, b - a, i, pull);
            a = b;
        }
        v
    }

    /// Reference sampler: steps the pad one forward-Euler step and one noise draw per
    /// 2-cycle read. Kept to cross-check [`Self::fast_measure_silicon`] statistically.
    pub fn fast_measure_silicon_reads(
        &mut self,
        floating_blocks: u32,
        min_sample_cycles: u32,
        measurement_blocks: u32,
    ) -> InfraredObservation {
        let recharge_start = self.now;
        let prep_stall = self.bus_stall(recharge_start);
        let release = ((recharge_start + SAMPLER_RELEASE_LEAD + prep_stall) / 3.0).ceil() * 3.0;
        let vdd_now = self.vdd_at(release);

        let recharge_cyc = if self.recharge_unfenced && prep_stall >= 8.0 {
            6.0
        } else {
            (release - recharge_start).max(SAMPLER_MIN_RECHARGE)
        };
        let i_rech = self.current_at(recharge_start);
        let mut v = recharge_pad_voltage(&self.pad, self.last_v, recharge_cyc, i_rech, vdd_now, true);

        // Ratiometric CMOS input trip threshold scales with live VDD minus half hysteresis.
        let trip_eff = (self.pad.trip_v * (vdd_now / 3.3) - 0.5 * self.pad.hyst_v).max(0.4);
        let mut t = release;
        let min_gap = u32::from(self.min_gap_cycles.max(2));
        let mut crossed = false;
        let mut crossed_floating = false;
        let mut first_read = false;
        let mut flt_cycles: u16 = 0;
        let mut gap: u32 = min_gap;

        if floating_blocks > 0 {
            let n_flt = floating_blocks * 18 - 1;
            v = self.step_split(v, t, SAMPLER_FIRST_READ, false);
            t += SAMPLER_FIRST_READ;
            if v + self.poll_noise_v(t) <= trip_eff {
                crossed = true;
                crossed_floating = true;
                gap = (t + SAMPLER_CROSSING_TAIL - release).round() as u32 + SAMPLER_FIRST_READ_GAP;
                first_read = true;
            }
            if !crossed {
                let burst = self.in_bus_burst(t);
                let mut flt_stall = 0u32;
                for _ in 0..n_flt {
                    let stall = self.poll_iter_stall(burst, 31, flt_stall);
                    flt_stall += stall;
                    let dt = 2.0 + f64::from(stall);
                    v = self.step_split(v, t, dt, false);
                    t += dt;
                    if v + self.poll_noise_v(t) <= trip_eff {
                        crossed = true;
                        crossed_floating = true;
                        gap = min_gap + flt_stall;
                        break;
                    }
                }
            }
            if !crossed {
                let loop_end = t;
                v = self.step_split(v, t, SAMPLER_FINAL_FLOAT_READ, false);
                t += SAMPLER_FINAL_FLOAT_READ;
                if v + self.poll_noise_v(t) <= trip_eff {
                    crossed = true;
                    crossed_floating = true;
                    gap = (t - loop_end).round().max(f64::from(min_gap)) as u32;
                }
            }
            if !crossed {
                let prev_t = t;
                let pull_on = ((prev_t - SAMPLER_FINAL_FLOAT_READ + SAMPLER_PULL_LEAD + self.bus_stall(prev_t)) / 3.0).ceil() * 3.0;
                let mut cur = prev_t;
                while cur < pull_on {
                    let nxt = (cur + 4.0).min(pull_on);
                    v = self.step_split(v, cur, nxt - cur, false);
                    cur = nxt;
                }
                t = pull_on;
                flt_cycles = ((t - release).round() as i64).clamp(0, 65535) as u16;
                let mut last_read = prev_t;
                for step in [SAMPLER_PULL_READ, SAMPLER_PULL_REENTRY] {
                    v = self.step_split(v, t, step, true);
                    t += step;
                    if v + self.poll_noise_v(t) <= trip_eff {
                        crossed = true;
                        gap = (t - last_read).round().max(f64::from(min_gap)) as u32;
                        break;
                    }
                    last_read = t;
                }
            }
        } else {
            v = self.step_split(v, t, SAMPLER_FIRST_READ, true);
            t += SAMPLER_FIRST_READ;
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
                v = self.step_split(v, t, dt, true);
                t += dt;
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

        let end_t = t + SAMPLER_CROSSING_TAIL;
        let dur = ((end_t - release).round() as i64).clamp(1, 65535) as u16;
        let flt_out = if crossed_floating { 0 } else { flt_cycles };
        if gap > 255 {
            flags |= INFRARED_ERROR_ACQUISITION_GAP;
            gap = 0;
        }
        self.last_v = v;
        let overhead = SAMPLER_OVERHEAD - if first_read { SAMPLER_FIRST_READ_SAVING } else { 0.0 }
            + self.bus_stall(end_t);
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

    /// Comparator-noise excursion no read can exceed except with probability
    /// below 1e-19: deterministic ripple and spike amplitudes plus 9 sigma of the
    /// Gaussian parts (white or AR(1) poll noise and pink noise, each unit marginal).
    fn noise_bound(&self) -> f64 {
        let mut b = self.ripple_v.max(0.0) + 9.0 * (self.poll_noise_rms.max(0.0) + self.pink_noise_rms.max(0.0));
        if !self.lull_phase {
            b += self.pfm_spike_v.max(0.0) + self.post_tx_pfm_v.max(0.0) + self.poisson_pfm_v.max(0.0);
        }
        b
    }

    /// Evolve the poll-noise processes across `reads` reads whose noise was never
    /// needed. The AR(1) state and the pink octaves land in exactly the distribution
    /// that `reads` individual draws would have produced. Poisson spikes are
    /// time-scheduled and catch up on the next real draw.
    fn advance_noise(&mut self, reads: u32) {
        if reads == 0 {
            return;
        }
        if self.poll_noise_rms > 0.0 && self.poll_noise_rho > 0.0 {
            let rho = self.poll_noise_rho.min(0.95);
            let rk = rho.powi(reads.min(i32::MAX as u32) as i32);
            let g = self.rng_gauss();
            self.ar1_noise = rk * self.ar1_noise + (1.0 - rk * rk).max(0.0).sqrt() * g;
        }
        if self.pink_noise_rms > 0.0 {
            let touched = if reads >= 32 {
                0x3f
            } else {
                (1..=reads).fold(0u32, |m, s| m | 1 << self.pink_step.wrapping_add(s).trailing_zeros().min(5))
            };
            self.pink_step = self.pink_step.wrapping_add(reads);
            for j in 0..6 {
                if touched & (1 << j) != 0 {
                    self.pink_octaves[j] = self.rng_gauss();
                }
            }
        }
    }

    /// One read at `t` of pad voltage `v`: reads that clear the trip point by more
    /// than the noise bound cannot flip and skip their draw.
    #[inline]
    fn read_crosses(&mut self, v: f64, t: f64, trip: f64, bound: f64, pending: &mut u32) -> bool {
        if v > trip + bound {
            *pending += 1;
            return false;
        }
        self.advance_noise(std::mem::take(pending));
        v + self.poll_noise_v(t) <= trip
    }

    /// The two-instruction poll loop: up to `n` reads, each 2 cycles plus any
    /// contention stall. Returns the accumulated stall at the crossing read.
    #[allow(clippy::too_many_arguments)]
    fn poll_phase(
        &mut self, pad: &mut PadSolver, t: &mut f64, n: u32, pull: bool,
        trip: f64, bound: f64, stalls: &mut Stalls, pending: &mut u32,
    ) -> Option<u32> {
        let mut k = 0u32;
        // Near the trip point the safe horizon only shrinks, so once it stops covering
        // the next read the rest of the phase goes read by read. A resistive pull-down
        // weakens as the pad falls, so its conservative horizon keeps being retried.
        let mut skipping = true;
        while k < n {
            let x = *t + 2.0 + f64::from(stalls.peek(k + 1));
            let safe_end = if skipping {
                let w_end = pad.window(self).end();
                if x > w_end {
                    pad.advance_to(self, w_end, pull);
                    continue;
                }
                let safe_end = pad.safe_until(w_end, pull, trip + bound);
                if safe_end < x && pad.nmos {
                    skipping = false;
                }
                safe_end
            } else {
                f64::NEG_INFINITY
            };
            if safe_end >= x {
                // The pad discharges monotonically, so every read before `safe_end` is safe.
                let mut last = *t;
                while k < n {
                    let s = stalls.peek(k + 1);
                    if s > 0 {
                        let xs = last + 2.0 + f64::from(s);
                        if xs > safe_end {
                            break;
                        }
                        stalls.consume(self, k + 1);
                        k += 1;
                        *pending += 1;
                        last = xs;
                        continue;
                    }
                    let fit = ((safe_end - last) * 0.5).floor().max(0.0) as u32;
                    let m = fit.min(stalls.next_index().saturating_sub(k + 1)).min(n - k);
                    if m == 0 {
                        break;
                    }
                    k += m;
                    *pending += m;
                    last += 2.0 * f64::from(m);
                }
                *t = last;
                pad.advance_to(self, last, pull);
                continue;
            }
            let s = stalls.consume(self, k + 1);
            k += 1;
            *t += 2.0 + f64::from(s);
            pad.advance_to(self, *t, pull);
            if self.read_crosses(pad.v, *t, trip, bound, pending) {
                return Some(stalls.acc);
            }
        }
        None
    }

    /// Simulate one `infrared_measure.S` sample on unified `pad_physics`.
    ///
    /// The pad is a charge integrator: between recharges its voltage follows the
    /// stored-charge curve `Q(v) = ∫C_eff dv` as photocurrent and the pull-down remove
    /// charge, independent of how often firmware reads it. Each read samples that
    /// voltage; comparator noise is drawn only where it could flip the read, and
    /// contention stalls are drawn as gaps between stall events.
    pub fn fast_measure_silicon(
        &mut self,
        floating_blocks: u32,
        min_sample_cycles: u32,
        measurement_blocks: u32,
    ) -> InfraredObservation {
        let window = MERGE_WINDOW.load(std::sync::atomic::Ordering::Relaxed);
        if window == 0 {
            return self.fast_measure_trip(floating_blocks, min_sample_cycles, measurement_blocks);
        }
        // The sampler fills a batch of slots per call. It merges only with a slot
        // after this one free, where an interrupted merge stores its trip.
        let last_slot = self.batch_slot + 1 >= FIRMWARE_CAPTURE_BATCH;
        self.batch_slot = if last_slot { 0 } else { self.batch_slot + 1 };
        if let Some(o) = self.merge_pending.take() {
            return o;
        }
        // Merging sampler: after a trip that crossed while floating, recharge and
        // release again rather than wait out the minimum period, while the next
        // trip, as long as the last, still ends inside the window.
        let first = self.fast_measure_trip(floating_blocks, 0, measurement_blocks);
        let first_release = first.end_cycle.wrapping_sub(u32::from(first.duration));
        if first.flags != 0 || first.floating_cycles != 0 || floating_blocks == 0 || last_slot {
            self.now = self.now.max(f64::from(first_release) + f64::from(min_sample_cycles));
            return first;
        }
        let (mut n, mut released, mut gaps, mut last) = (1u32, u32::from(first.duration), u32::from(first.sample_gap_cycles), first);
        while n < 8 {
            // A trip short enough to merge takes the whole decision (the
            // sampler's early exit spares longer ones).
            if u32::from(last.duration) + SAMPLER_MERGE_LEAD <= window {
                self.now += SAMPLER_MERGE_DECISION;
            }
            let next_end = self.now + SAMPLER_RELEASE_LEAD + f64::from(last.duration);
            if next_end - f64::from(first_release) > f64::from(window) { break; }
            self.now -= SAMPLER_CLOSE;
            let t = self.fast_measure_trip(floating_blocks, 0, measurement_blocks);
            if t.flags != 0 || t.floating_cycles != 0 {
                self.merge_pending = Some(t);
                break;
            }
            n += 1;
            released += u32::from(t.duration);
            gaps += u32::from(t.sample_gap_cycles);
            last = t;
            // Folding the trip into the open reading, before the next decision.
            self.now += SAMPLER_MERGE_FOLD;
        }
        // The minimum period runs from the reading's first release: the window
        // already bounds the reading rate, and a merged reading outlasts it.
        self.now = self.now.max(f64::from(first_release) + f64::from(min_sample_cycles));
        if n == 1 { return first; }
        InfraredObservation {
            end_cycle: last.end_cycle,
            duration: last.end_cycle.wrapping_sub(first_release).min(65535) as u16,
            flags: ((n - 1) << 3) as u8,
            sample_gap_cycles: gaps.min(255) as u8,
            floating_blocks: floating_blocks as u16,
            floating_cycles: released.min(65535) as u16,
        }
    }

    fn fast_measure_trip(
        &mut self,
        floating_blocks: u32,
        min_sample_cycles: u32,
        measurement_blocks: u32,
    ) -> InfraredObservation {
        for _ in 0..NOISE_STREAM.load(std::sync::atomic::Ordering::Relaxed) {
            let _ = self.rng_u32();
        }
        let recharge_start = self.now;
        let prep_stall = self.bus_stall(recharge_start);
        let release = ((recharge_start + SAMPLER_RELEASE_LEAD + prep_stall) / 3.0).ceil() * 3.0;
        let vdd_now = self.vdd_at(release);

        let recharge_cyc = if self.recharge_unfenced && prep_stall >= 8.0 {
            6.0
        } else {
            (release - recharge_start).max(SAMPLER_MIN_RECHARGE)
        };
        let i_rech = self.current_at(recharge_start);
        let v_release = recharge_pad_voltage(&self.pad, self.last_v, recharge_cyc, i_rech, vdd_now, true);

        // Ratiometric CMOS input trip threshold scales with live VDD minus half hysteresis.
        let trip_eff = (self.pad.trip_v * (vdd_now / 3.3) - 0.5 * self.pad.hyst_v).max(0.4);
        let bound = self.noise_bound();
        let mut pad = PadSolver::new(&self.pad, release, v_release);
        let mut pending = 0u32;
        let mut t = release;
        let min_gap = u32::from(self.min_gap_cycles.max(2));
        let mut crossed = false;
        let mut crossed_floating = false;
        let mut first_read = false;
        let mut flt_cycles: u16 = 0;
        let mut gap: u32 = min_gap;

        if floating_blocks > 0 {
            let n_flt = floating_blocks * 18 - 1;
            t += SAMPLER_FIRST_READ;
            pad.advance_to(self, t, false);
            if self.read_crosses(pad.v, t, trip_eff, bound, &mut pending) {
                crossed = true;
                crossed_floating = true;
                gap = (t + SAMPLER_CROSSING_TAIL - release).round() as u32 + SAMPLER_FIRST_READ_GAP;
                first_read = true;
            }
            if !crossed {
                let burst = self.in_bus_burst(t);
                let mut stalls = Stalls::new(self, if burst { 31 } else { 2047 });
                if let Some(acc) = self.poll_phase(&mut pad, &mut t, n_flt, false, trip_eff, bound, &mut stalls, &mut pending) {
                    crossed = true;
                    crossed_floating = true;
                    gap = min_gap + acc;
                }
            }
            if !crossed {
                let loop_end = t;
                t += SAMPLER_FINAL_FLOAT_READ;
                pad.advance_to(self, t, false);
                if self.read_crosses(pad.v, t, trip_eff, bound, &mut pending) {
                    crossed = true;
                    crossed_floating = true;
                    gap = (t - loop_end).round().max(f64::from(min_gap)) as u32;
                }
            }
            if !crossed {
                let prev_t = t;
                let pull_on = ((prev_t - SAMPLER_FINAL_FLOAT_READ + SAMPLER_PULL_LEAD + self.bus_stall(prev_t)) / 3.0).ceil() * 3.0;
                pad.advance_to(self, pull_on, false);
                t = pull_on;
                flt_cycles = ((t - release).round() as i64).clamp(0, 65535) as u16;
                let mut last_read = prev_t;
                for step in [SAMPLER_PULL_READ, SAMPLER_PULL_REENTRY] {
                    t += step;
                    pad.advance_to(self, t, true);
                    if self.read_crosses(pad.v, t, trip_eff, bound, &mut pending) {
                        crossed = true;
                        gap = (t - last_read).round().max(f64::from(min_gap)) as u32;
                        break;
                    }
                    last_read = t;
                }
            }
        } else {
            t += SAMPLER_FIRST_READ;
            pad.advance_to(self, t, true);
            if self.read_crosses(pad.v, t, trip_eff, bound, &mut pending) {
                crossed = true;
                gap = (t - recharge_start).round().max(12.0) as u32;
            }
        }

        let mut flags: u8 = 0;
        if !crossed {
            // Exact firmware budget: (INFRARED_MEASUREMENT_BLOCKS - floating_blocks) * 18 - 3.
            let n_pull = (measurement_blocks.saturating_sub(floating_blocks) * 18).saturating_sub(3);
            let burst = self.in_bus_burst(t);
            let mut stalls = Stalls::new(self, if burst { 7 } else { 2047 });
            match self.poll_phase(&mut pad, &mut t, n_pull, true, trip_eff, bound, &mut stalls, &mut pending) {
                Some(acc) => {
                    crossed = true;
                    gap = min_gap + acc;
                }
                None => {
                    flags |= INFRARED_ERROR_ACQUISITION_GAP;
                    gap = 0;
                }
            }
        }
        let _ = crossed;
        self.advance_noise(pending);
        while self.cursor < self.pulses.len() && self.pulses[self.cursor].off <= t {
            self.cursor += 1;
        }

        let end_t = t + SAMPLER_CROSSING_TAIL;
        let dur = ((end_t - release).round() as i64).clamp(1, 65535) as u16;
        let flt_out = if crossed_floating { 0 } else { flt_cycles };
        if gap > 255 {
            flags |= INFRARED_ERROR_ACQUISITION_GAP;
            gap = 0;
        }
        self.last_v = pad.v;
        let overhead = SAMPLER_OVERHEAD - if first_read { SAMPLER_FIRST_READ_SAVING } else { 0.0 }
            + self.bus_stall(end_t);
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

/* =========================================================================
 * Charge-integrator pad solver
 * ========================================================================= */

/// Selects an independent random realization for every channel: each observation
/// first discards this many draws. 0 reproduces the historical streams. Results that
/// change with the stream are draws from a distribution, not properties of the model.
pub static NOISE_STREAM: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);

include!(concat!(env!("OUT_DIR"), "/firmware_timing.rs"));
/// The merging sampler's window in cycles, the firmware's unless set (IR_MERGE_WINDOW);
/// 0 is one trip per reading.
pub static MERGE_WINDOW: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(FIRMWARE_MERGE_WINDOW);

/// Grid shared with the junction-capacitance LUT, so `C_eff(v)` is exactly
/// piecewise linear between nodes for 0 <= v < 3.6 V and the charge curve
/// below is its exact integral there.
const CURVE_DV: f64 = CJ_LUT_MAX_V / CJ_LUT_STEPS as f64;
const CURVE_LO: i32 = -70;
const CURVE_HI: i32 = 600;
/// Longest photocurrent window. Interferer marks are all wider (>= 1071 cycles),
/// so no window can hide a whole mark; pulses split windows explicitly.
const WINDOW_MAX_CYCLES: f64 = 512.0;
/// Triode / resistive pull-down substep (well under the ~64-cycle C/(dI/dV) time constant).
const PULL_SUBSTEP_CYCLES: f64 = 8.0;
const NMOS_SAT_V: f64 = 1.8;
const V_FLOOR: f64 = -0.48;

#[inline(always)]
fn curve_node(i: usize) -> f64 {
    f64::from(CURVE_LO + i as i32) * CURVE_DV
}

/// Stored pad charge `Q(v) = ∫ C_eff(u) du` above the grid floor, in pC.
struct ChargeCurve {
    c: Vec<f64>,
    q: Vec<f64>,
    /// `index[j]` is the cell holding charge `j / index_scale`, for O(1) inversion.
    index: Vec<u16>,
    index_scale: f64,
}

impl ChargeCurve {
    fn new(pad: &PadParams) -> Self {
        let n = (CURVE_HI - CURVE_LO) as usize;
        let c: Vec<f64> = (0..=n).map(|i| pad.effective_cap_pf(curve_node(i))).collect();
        let mut q = Vec::with_capacity(n + 1);
        q.push(0.0);
        for i in 0..n {
            q.push(q[i] + 0.5 * (c[i] + c[i + 1]) * CURVE_DV);
        }
        // Uniform charge bins at least as fine as the finest cell, so each bin
        // starts within one cell of its answer.
        let min_cell = (0..n).map(|i| q[i + 1] - q[i]).fold(f64::INFINITY, f64::min);
        let index_scale = 1.0 / min_cell;
        let bins = (q[n] * index_scale).ceil() as usize + 1;
        let mut index = Vec::with_capacity(bins);
        let mut cell = 0usize;
        for j in 0..bins {
            let qj = j as f64 / index_scale;
            while cell + 1 < n && q[cell + 1] <= qj {
                cell += 1;
            }
            index.push(cell as u16);
        }
        Self { c, q, index, index_scale }
    }

    #[inline]
    fn q_at(&self, v: f64) -> f64 {
        let cells = self.c.len() - 1;
        let x = ((v - curve_node(0)) / CURVE_DV).clamp(0.0, cells as f64 - 1e-9);
        let i = x as usize;
        let f = (x - i as f64) * CURVE_DV;
        let slope = (self.c[i + 1] - self.c[i]) / CURVE_DV;
        self.q[i] + f * (self.c[i] + 0.5 * slope * f)
    }

    /// Voltage holding charge `q`.
    #[inline]
    fn v_at(&self, q: f64) -> f64 {
        let cells = self.c.len() - 1;
        let j = ((q.max(0.0) * self.index_scale) as usize).min(self.index.len() - 1);
        let mut i = usize::from(self.index[j]);
        while i + 1 < cells && q >= self.q[i + 1] {
            i += 1;
        }
        let dq = (q - self.q[i]).max(0.0);
        let c0 = self.c[i];
        let slope = (self.c[i + 1] - c0) / CURVE_DV;
        let f = 2.0 * dq / (c0 + (c0 * c0 + 2.0 * slope * dq).max(0.0).sqrt());
        (curve_node(i) + f).max(V_FLOOR)
    }
}

fn charge_curve(pad: &PadParams) -> std::rc::Rc<ChargeCurve> {
    use std::cell::RefCell;
    use std::rc::Rc;
    type Cache = Vec<((u64, bool), Rc<ChargeCurve>)>;
    thread_local! {
        static CURVES: RefCell<Cache> = const { RefCell::new(Vec::new()) };
    }
    let key = (pad.capacitance_pf.to_bits(), pad.nonlinear_cap);
    CURVES.with(|cache| {
        let mut cache = cache.borrow_mut();
        if let Some((_, curve)) = cache.iter().find(|(k, _)| *k == key) {
            return curve.clone();
        }
        let curve = Rc::new(ChargeCurve::new(pad));
        if cache.len() >= 16 {
            cache.remove(0);
        }
        cache.push((key, curve.clone()));
        curve
    })
}

/// A photocurrent waveform the pad solver can integrate: its value (µA) at a cycle no
/// earlier than the solver's time, and the next cycle after `after` at which it may jump.
/// Other steps are found by window refinement, so `next_edge` only has to be honest.
pub trait Light {
    fn current(&self, t: f64) -> f64;
    fn next_edge(&self, after: f64) -> f64;
}

impl Light for SiliconChannel {
    #[inline]
    fn current(&self, t: f64) -> f64 { self.current_peek(t) }
    fn next_edge(&self, after: f64) -> f64 { self.next_light_edge(after) }
}

/// Photocurrent over `[a, a + h]` as the quadratic through its ends and midpoint.
#[derive(Clone, Copy)]
struct LightWindow {
    a: f64,
    h: f64,
    ia: f64,
    alpha: f64,
    beta: f64,
}

impl LightWindow {
    #[inline(always)]
    fn end(&self) -> f64 {
        self.a + self.h
    }

    /// ∫ I dt from the window start to `x`, in µA·cycles.
    #[inline(always)]
    fn cum(&self, x: f64) -> f64 {
        let s = x - self.a;
        s * (self.ia + s * (0.5 * self.alpha + s * self.beta * (1.0 / 3.0)))
    }
}

/// Pad node state: charge on the stored-charge curve, advanced by integrating light and
/// pull-down current. Results do not depend on how often the pad is sampled.
pub struct PadSolver {
    curve: std::rc::Rc<ChargeCurve>,
    nmos: bool,
    i_sat: f64,
    r_pd_kohm: f64,
    t: f64,
    q: f64,
    v: f64,
    win: Option<LightWindow>,
    next_ia: Option<(f64, f64)>,
    h_next: f64,
}

impl PadSolver {
    pub fn new(pad: &PadParams, t: f64, v: f64) -> Self {
        let curve = charge_curve(pad);
        let q = curve.q_at(v);
        Self {
            curve,
            nmos: pad.nmos_pulldown,
            i_sat: 3300.0 / (pad.r_pd_kohm * 1.15),
            r_pd_kohm: pad.r_pd_kohm,
            t,
            q,
            v,
            win: None,
            next_ia: None,
            h_next: WINDOW_MAX_CYCLES,
        }
    }

    /// Internal pull-down current at `v` (µA): NMOS square law below saturation.
    #[inline(always)]
    fn i_pd(&self, v: f64) -> f64 {
        if v <= 0.0 {
            0.0
        } else if self.nmos {
            if v >= NMOS_SAT_V { self.i_sat } else { let r = v / NMOS_SAT_V; self.i_sat * (2.0 * r - r * r) }
        } else {
            v * 1000.0 / self.r_pd_kohm
        }
    }

    /// The photocurrent window containing the solver time, built on demand. Windows
    /// end at pulse discontinuities and halve until their midpoint matches linear
    /// interpolation, so unannounced steps (PWM, remotes) shrink them to ~1 cycle.
    fn window<L: Light>(&mut self, ch: &L) -> LightWindow {
        if let Some(w) = self.win {
            if self.t >= w.a && self.t < w.end() {
                return w;
            }
        }
        let a = self.t;
        let edge = ch.next_edge(a);
        let ia = match self.next_ia {
            Some((at, i)) if at == a => i,
            _ => ch.current(a),
        };
        let mut h = self.h_next.min(edge - a);
        let mut halved = false;
        loop {
            let at_edge = !halved && a + h >= edge;
            let ib = ch.current(if at_edge { edge - 1e-6 } else { a + h });
            let im = ch.current(a + 0.5 * h);
            if h <= 1.0 || (im - 0.5 * (ia + ib)).abs() <= 1e-3 * (ia.abs() + ib.abs()) + 1e-3 {
                let w = LightWindow {
                    a,
                    h,
                    ia,
                    alpha: (-3.0 * ia + 4.0 * im - ib) / h,
                    beta: 2.0 * (ia - 2.0 * im + ib) / (h * h),
                };
                self.next_ia = if at_edge { None } else { Some((a + h, ib)) };
                self.h_next = if halved { (2.0 * h).min(WINDOW_MAX_CYCLES) } else { WINDOW_MAX_CYCLES };
                self.win = Some(w);
                return w;
            }
            h *= 0.5;
            halved = true;
        }
    }

    /// Conservative pad voltage at `x` inside the current window: the pull-down only
    /// weakens as the pad falls, so charging it at today's value never overstates `v`.
    #[inline]
    fn peek_v(&self, x: f64, pull: bool) -> f64 {
        let w = self.win.expect("window");
        let i_pd = if pull { self.i_pd(self.v) } else { 0.0 };
        let removed = (w.cum(x) - w.cum(self.t) + i_pd * (x - self.t)) * (1.0 / 240.0);
        self.curve.v_at(self.q - removed)
    }

    /// Time in `[t, x]` at which window photocurrent plus a constant pull-down has removed
    /// `target` µA·cycles. Removal is monotone (current > 0), so safeguarded Newton converges
    /// in a few steps; returns a time whose removal does not exceed `target`.
    fn removal_time(&self, w: &LightWindow, x: f64, i_pd: f64, target: f64) -> f64 {
        let base = w.cum(self.t);
        let removed = |m: f64| w.cum(m) - base + i_pd * (m - self.t);
        let (mut lo, mut hi) = (self.t, x);
        let mut m = self.t + (x - self.t) * (target / removed(x).max(1e-300)).clamp(0.0, 1.0);
        for _ in 0..8 {
            let r = removed(m) - target;
            if r < 0.0 { lo = m; } else { hi = m; }
            if r.abs() < 1e-9 * target.abs().max(1.0) || hi - lo < 1e-4 {
                break;
            }
            let s = m - self.t;
            let slope = (w.ia + s * (w.alpha + s * w.beta)) + i_pd;
            let next = m - r / slope.max(1e-12);
            m = if next > lo && next < hi { next } else { 0.5 * (lo + hi) };
        }
        // Newton usually converges from one side; back off to the nearest time whose
        // removal provably stays within `target`.
        for back in [0.0, 1e-6, 1e-3] {
            let c = (m - back).max(self.t);
            if removed(c) <= target {
                return c.max(lo);
            }
        }
        lo
    }

    /// Latest time in `[t, x]` before which the conservative voltage stays above `level`.
    fn safe_until(&self, x: f64, pull: bool, level: f64) -> f64 {
        if self.peek_v(x, pull) > level {
            return x;
        }
        if self.v <= level {
            return self.t;
        }
        let w = self.win.expect("window");
        let i_pd = if pull { self.i_pd(self.v) } else { 0.0 };
        self.removal_time(&w, x, i_pd, (self.q - self.curve.q_at(level)) * 240.0)
    }

    /// Advance the node to `x`, integrating photocurrent and pull-down charge.
    pub fn advance_to<L: Light>(&mut self, ch: &L, x: f64, pull: bool) {
        while self.t < x {
            if self.v <= V_FLOOR {
                // Charge only leaves the node, so a pad at its clamp stays there.
                self.t = x;
                break;
            }
            let w = self.window(ch);
            let seg_end = x.min(w.end());
            // Below 0 V the pull-down carries no current, so light alone discharges the node.
            let closed = !pull || (self.nmos && self.v >= NMOS_SAT_V) || self.v <= 0.0;
            if closed {
                let i_pd = if pull && self.v > 0.0 { self.i_sat } else { 0.0 };
                let removed = (w.cum(seg_end) - w.cum(self.t) + i_pd * (seg_end - self.t)) * (1.0 / 240.0);
                let q_end = self.q - removed;
                let v_end = self.curve.v_at(q_end);
                if pull && self.v >= NMOS_SAT_V && v_end < NMOS_SAT_V {
                    // Saturation ends inside this segment: stop where the pad reaches 1.8 V.
                    let target = (self.q - self.curve.q_at(NMOS_SAT_V)) * 240.0;
                    let t_sat = self.removal_time(&w, seg_end, self.i_sat, target);
                    let base = w.cum(self.t);
                    self.q -= (w.cum(t_sat) - base + self.i_sat * (t_sat - self.t)) * (1.0 / 240.0);
                    self.v = self.curve.v_at(self.q).min(NMOS_SAT_V - 1e-12);
                    self.t = t_sat;
                    continue;
                }
                self.q = q_end;
                self.v = v_end;
                self.t = seg_end;
            } else {
                // Pull-down current depends on v: midpoint steps on the charge curve.
                let h = (seg_end - self.t).min(PULL_SUBSTEP_CYCLES);
                let t1 = self.t + h;
                let tm = self.t + 0.5 * h;
                let c0 = w.cum(self.t);
                let q_half = self.q - (w.cum(tm) - c0 + self.i_pd(self.v) * 0.5 * h) * (1.0 / 240.0);
                let v_half = self.curve.v_at(q_half);
                self.q -= (w.cum(t1) - c0 + self.i_pd(v_half) * h) * (1.0 / 240.0);
                self.v = self.curve.v_at(self.q);
                self.t = t1;
            }
        }
    }
}

/// Contention stalls inside the poll loop. Each read stalls with probability
/// `1/(mask+1)`, so reads between stalls are geometric: one draw per stall event
/// instead of one per read. The firmware's 22-cycle accumulator cap ends the stalls.
struct Stalls {
    on: bool,
    ln_keep: f64,
    next: u32,
    size: u32,
    acc: u32,
}

impl Stalls {
    fn new(ch: &mut SiliconChannel, mask: u32) -> Self {
        let on = ch.bursty_stalls && !(ch.cal_phase && ch.no_cal_stalls);
        let mut s = Self { on, ln_keep: (1.0 - 1.0 / (f64::from(mask) + 1.0)).ln(), next: u32::MAX, size: 0, acc: 0 };
        if on {
            s.draw(ch, 0);
        }
        s
    }

    fn draw(&mut self, ch: &mut SiliconChannel, after: u32) {
        let u = 1.0 - ch.rng_f64();
        let gap = (1.0 + (u.ln() / self.ln_keep).floor()).min(1e9) as u32;
        self.next = after.saturating_add(gap.max(1));
        self.size = 1 + ch.rng_u32() % 3;
    }

    #[inline(always)]
    fn peek(&self, read: u32) -> u32 {
        if self.on && read == self.next { self.size.min(22 - self.acc) } else { 0 }
    }

    #[inline(always)]
    fn next_index(&self) -> u32 {
        if self.on { self.next } else { u32::MAX }
    }

    fn consume(&mut self, ch: &mut SiliconChannel, read: u32) -> u32 {
        let s = self.peek(read);
        if self.on && read == self.next {
            self.acc += s;
            if self.acc >= 22 { self.on = false; } else { self.draw(ch, read); }
        }
        s
    }
}

#[cfg(test)]
mod solver_tests {
    use super::*;

    fn channel(f: impl Fn(&mut SiliconChannel)) -> SiliconChannel {
        let mut c = SiliconChannel { bursty_stalls: false, ..SiliconChannel::default() };
        f(&mut c);
        c
    }

    fn run(mut c: SiliconChannel, reads: bool, fb: u32, n: usize) -> Vec<InfraredObservation> {
        (0..n)
            .map(|_| if reads { c.fast_measure_silicon_reads(fb, 224, 48) } else { c.fast_measure_silicon(fb, 224, 48) })
            .collect()
    }

    /// Noise-free, stall-free channels: the charge solution and the 2-cycle Euler
    /// steps describe the same circuit, so crossings agree to within a read.
    #[test]
    fn deterministic_crossings_match_read_stepping() {
        let cases: Vec<(&str, SiliconChannel, u32)> = vec![
            ("dark pulled", channel(|c| c.ambient = 1.5), 12),
            ("room floating", channel(|c| c.ambient = 20.0), 12),
            ("daylight", channel(|c| c.ambient = 150.0), 12),
            ("direct pulled", channel(|c| c.ambient = 1.5), 0),
            ("slow pad", channel(|c| { c.ambient = 3.0; c.pad.capacitance_pf = 50.0; c.pad.r_pd_kohm = 80.0; }), 12),
            ("linear pull-down", channel(|c| { c.ambient = 2.0; c.pad.nmos_pulldown = false; }), 6),
            ("flicker", channel(|c| { c.ambient = 8.0; c.flicker_pp_ua = 6.0; }), 12),
            ("pwm room", channel(|c| { c.ambient = 4.0; c.pwm_hz = 1250.0; c.pwm_ua = 6.0; }), 12),
            ("pulse train", channel(|c| {
                c.ambient = 1.5;
                c.pulses = (0..40).map(|i| { let on = 20_000.0 + f64::from(i) * 2083.0; ScaledPulse { on, off: on + 390.0, peak_ua: 28.5 } }).collect();
                c.tail1 = 0.05; c.tau1 = 300.0;
            }), 12),
        ];
        for (name, c, fb) in cases {
            // Same starting state for both models at each of 2000 start times, so
            // run-to-run drift cannot move one model across a light edge.
            let mut worst = 0i32;
            let mut warm = c.clone();
            for _ in 0..2000 {
                let start = warm.clone();
                warm.fast_measure_silicon_reads(fb, 224, 48);
                let x = start.clone().fast_measure_silicon_reads(fb, 224, 48);
                let y = start.clone().fast_measure_silicon(fb, 224, 48);
                assert_eq!(x.flags, y.flags, "{name}: flags at {}", start.now);
                let d = (i32::from(x.duration) - i32::from(y.duration)).abs();
                worst = worst.max(d);
            }
            assert!(worst <= 2, "{name}: duration differs by {worst} cycles");
        }
    }

    /// Noisy, stalling channels: per-seed draws differ, the distributions must not.
    #[test]
    fn noisy_statistics_match_read_stepping() {
        let cases: Vec<(&str, SiliconChannel, u32)> = vec![
            ("white noise near trip", channel(|c| { c.ambient = 1.5; c.poll_noise_rms = 0.004; c.bursty_stalls = true; }), 12),
            ("ar1 + pink + ripple", channel(|c| { c.ambient = 20.0; c.poll_noise_rms = 0.003; c.poll_noise_rho = 0.6; c.pink_noise_rms = 0.002; c.ripple_v = 0.004; c.bursty_stalls = true; }), 12),
            ("pfm spikes", channel(|c| { c.ambient = 1.5; c.pfm_spike_v = 0.03; c.poll_noise_rms = 0.001; c.bursty_stalls = true; }), 12),
        ];
        for (name, c, fb) in cases {
            let stats = |o: &[InfraredObservation]| {
                let n = o.len() as f64;
                let d: Vec<f64> = o.iter().map(|x| f64::from(x.duration)).collect();
                let mean = d.iter().sum::<f64>() / n;
                let sd = (d.iter().map(|x| (x - mean).powi(2)).sum::<f64>() / n).sqrt();
                let gap = o.iter().map(|x| f64::from(x.sample_gap_cycles)).sum::<f64>() / n;
                (mean, sd, gap)
            };
            let (ma, sa, ga) = stats(&run(c.clone(), true, fb, 20_000));
            let (mb, sb, gb) = stats(&run(c, false, fb, 20_000));
            eprintln!("{name}: reads mean={ma:.2} sd={sa:.2} gap={ga:.3} | solver mean={mb:.2} sd={sb:.2} gap={gb:.3}");
            assert!((ma - mb).abs() <= 1.0 + 0.05 * sa, "{name}: mean {ma} vs {mb}");
            assert!((sa - sb).abs() <= 0.15 * sa.max(1.0), "{name}: sd {sa} vs {sb}");
            assert!((ga - gb).abs() <= 0.05 * ga.max(1.0), "{name}: gap {ga} vs {gb}");
        }
    }
}

#[cfg(test)]
mod solver_bench {
    use super::*;
    #[test]
    #[ignore]
    fn ns_per_observation() {
        let pulses = |c: &mut SiliconChannel, sig: f64| {
            c.pulses = (0..4000).map(|i| { let on = 20_000.0 + f64::from(i) * 2083.0; ScaledPulse { on, off: on + 390.0, peak_ua: sig } }).collect();
        };
        let cases: Vec<(&str, SiliconChannel, u32)> = vec![
            ("dark quiet", SiliconChannel { ambient: 1.5, ..Default::default() }, 12),
            ("dark quiet no stalls", SiliconChannel { ambient: 1.5, bursty_stalls: false, ..Default::default() }, 12),
            ("dark weak signal noisy", { let mut c = SiliconChannel { ambient: 1.5, poll_noise_rms: 0.003, pfm_spike_v: 0.03, ..Default::default() }; pulses(&mut c, 3.0); c }, 12),
            ("room flicker pwm", SiliconChannel { ambient: 10.0, flicker_pp_ua: 4.0, pwm_hz: 1250.0, pwm_ua: 6.0, poll_noise_rms: 0.002, ..Default::default() }, 8),
            ("daylight", SiliconChannel { ambient: 150.0, poll_noise_rms: 0.002, ..Default::default() }, 12),
            ("signal with tails", { let mut c = SiliconChannel { ambient: 2.0, tail1: 0.08, tau1: 400.0, power_law_tail_share: 0.05, power_law_tail_tau: 300.0, poll_noise_rms: 0.002, ..Default::default() }; pulses(&mut c, 28.5); c }, 12),
            ("ar1 pink ripple", SiliconChannel { ambient: 1.5, poll_noise_rms: 0.003, poll_noise_rho: 0.6, pink_noise_rms: 0.002, ripple_v: 0.005, ..Default::default() }, 12),
        ];
        for (name, c, fb) in cases {
            let n = 20_000;
            let mut a = c.clone();
            let t0 = std::time::Instant::now();
            for _ in 0..n { a.fast_measure_silicon_reads(fb, 224, 48); }
            let old = t0.elapsed().as_nanos() as f64 / n as f64;
            let mut b = c.clone();
            let t1 = std::time::Instant::now();
            for _ in 0..n { b.fast_measure_silicon(fb, 224, 48); }
            let new = t1.elapsed().as_nanos() as f64 / n as f64;
            eprintln!("{name:26} reads {old:7.0} ns  solver {new:7.0} ns  ({:.1}x)", old / new);
        }
    }
}
/// The arbiter between the two samplers is the circuit: a converged fine-step
/// integration of the same pull-down discharge. Per-read Euler runs ~1 mV low here.
#[cfg(test)]
#[test]
fn pulled_discharge_against_fine_reference() {
    let pad = PadParams { contact_ohm: 0.0, ..PadParams::default() };
    let ch = SiliconChannel { ambient: 1.5, ..Default::default() };
    for (v0, cycles) in [(3.25, 120.0), (2.2, 60.0), (1.9, 30.0)] {
        // Old model: one Euler step per 2-cycle read.
        let mut v_old = v0;
        let mut t = 0.0;
        while t < cycles { v_old = step_pad_voltage(&pad, v_old, 2.0, 1.5, true); t += 2.0; }
        // Fine reference: 1/256-cycle Euler steps, converged to < 1 µV.
        let mut v_fine = v0;
        let h = 1.0 / 256.0;
        let mut t = 0.0;
        while t < cycles - 1e-9 { v_fine = step_pad_voltage(&pad, v_fine, h, 1.5, true); t += h; }
        let mut s = PadSolver::new(&pad, 10_000.0, v0);
        s.advance_to(&ch, 10_000.0 + cycles, true);
        eprintln!("v0={v0} after {cycles} cyc: fine={v_fine:.5} solver={:.5} (err {:+.2} mV) old-reads={v_old:.5} (err {:+.2} mV)", s.v, (s.v - v_fine) * 1e3, (v_old - v_fine) * 1e3);
        assert!((s.v - v_fine).abs() < 2e-4, "solver drifts {:.3} mV from the converged discharge", (s.v - v_fine) * 1e3);
    }
}

/// The scheduled noise regime bounds every cycle it claims to cover.
#[cfg(test)]
#[test]
fn stress_noise_regime_bounds_the_noise() {
    for seed in [1u32, 7, 0x9e37_79b9] {
        for tx in [None, Some(3_000_000u64)] {
            let mut c = 0u64;
            while c < 6_000_000 {
                let (bound, end) = stress_noise_regime(c, seed, tx);
                assert!(end > c);
                let mut x = c;
                while x < end.min(c + 5_000) {
                    let n = bipolar_stress_noise_v(x, seed, tx).abs();
                    assert!(n <= bound, "seed {seed} tx {tx:?} cycle {x}: |noise| {n} > bound {bound}");
                    x += 1;
                }
                c = end;
            }
        }
    }
    assert_eq!(stress_noise_regime(123, 0, Some(5)).0, 0.0);
}
