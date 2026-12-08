//! FFI bindings to the compiled production C firmware (`libir_firmware.a`).

use stickwalker_e2e::pad_physics::{
    DiodeBiasWindow, InfraredCalibration, InfraredDecodedByte, InfraredObservation,
};
use std::ffi::c_void;

extern "C" {
    fn ir_dec_new() -> *mut c_void;
    fn ir_dec_free(d: *mut c_void);
    fn ir_dec_set_pad_probe(d: *mut c_void, floating_blocks: u32, probe_dur: u16, probe_flt: u16);
    fn ir_dec_set_window(d: *mut c_void, floating_blocks: u32);
    fn ir_dec_measure_noise(d: *mut c_void, obs: *const InfraredObservation, count: u32);
    fn ir_dec_rearm(d: *mut c_void);
    fn ir_dec_consume(
        d: *mut c_void, obs: *const InfraredObservation, count: u32,
        consumed: *mut u32, byte: *mut InfraredDecodedByte,
    ) -> bool;
    fn ir_dec_is_idle(d: *const c_void) -> bool;
    fn ir_dec_q_v_allow(d: *const c_void) -> i32;
    fn ir_dec_effective_q_v(d: *const c_void) -> i32;
    fn ir_dec_digest(d: *const c_void) -> u64;
    fn ir_dec_state(d: *const c_void, out: *mut u8, cap: usize) -> usize;
    fn ir_dec_sizeof() -> usize;

    pub fn ir_cal_observe(cal: *mut InfraredCalibration, longest: u32, first_pulled_deadzone: bool);
    pub fn ir_cal_finish_probe(cal: *mut InfraredCalibration);
    pub fn ir_cal_adapt(
        cal: *mut InfraredCalibration, duration: u32, floating_cycles: u32,
        timed_out: bool, idle: bool,
    ) -> i32;
    pub fn ir_diode_bias_state(windows: *const DiodeBiasWindow) -> i32;

    fn ir_const_calibration_samples() -> u32;
    fn ir_const_calibration_timeout_us() -> u32;
    fn ir_const_recharge_unfenced() -> u32;
    fn ir_const_initial_float_blocks() -> u32;
    fn ir_const_min_sample_cycles() -> u32;
    fn ir_const_max_quiet_variation() -> u32;
    fn ir_const_measurement_blocks() -> u32;
    fn ir_const_capture_batch() -> u32;
    fn ir_const_diode_drive_cap() -> u32;
    fn ir_const_diode_drive_mv() -> u32;
}

pub struct Decoder {
    ptr: *mut c_void,
}

impl Decoder {
    pub fn new() -> Self {
        let ptr = unsafe { ir_dec_new() };
        assert!(!ptr.is_null(), "ir_dec_new failed");
        Self { ptr }
    }
    pub fn sizeof() -> usize { unsafe { ir_dec_sizeof() } }
    pub fn set_pad_probe(&mut self, blocks: u32, probe_dur: u16, probe_flt: u16) {
        unsafe { ir_dec_set_pad_probe(self.ptr, blocks, probe_dur, probe_flt) }
    }
    pub fn set_window(&mut self, blocks: u32) { unsafe { ir_dec_set_window(self.ptr, blocks) } }
    pub fn measure_noise(&mut self, obs: &[InfraredObservation]) {
        unsafe { ir_dec_measure_noise(self.ptr, obs.as_ptr(), obs.len() as u32) }
    }
    pub fn rearm(&mut self) { unsafe { ir_dec_rearm(self.ptr) } }
    pub fn consume(&mut self, obs: &[InfraredObservation]) -> (usize, Option<InfraredDecodedByte>) {
        let (mut consumed, mut byte) = (0u32, InfraredDecodedByte::default());
        let got = unsafe {
            ir_dec_consume(self.ptr, obs.as_ptr(), obs.len() as u32, &mut consumed, &mut byte)
        };
        (consumed as usize, got.then_some(byte))
    }
    pub fn is_idle(&self) -> bool { unsafe { ir_dec_is_idle(self.ptr) } }
    pub fn q_v_allow(&self) -> i32 { unsafe { ir_dec_q_v_allow(self.ptr) } }
    pub fn effective_q_v(&self) -> i32 { unsafe { ir_dec_effective_q_v(self.ptr) } }
    /// A hash of all decision-making decoder state, for equivalence checks.
    pub fn digest(&self) -> u64 { unsafe { ir_dec_digest(self.ptr) } }
    /// The decision-making decoder state bytes, for locating an equivalence difference.
    pub fn state(&self) -> Vec<u8> {
        let mut buf = vec![0u8; 8192];
        let n = unsafe { ir_dec_state(self.ptr, buf.as_mut_ptr(), buf.len()) };
        buf.truncate(n);
        buf
    }
}

impl Drop for Decoder {
    fn drop(&mut self) { unsafe { ir_dec_free(self.ptr) } }
}

#[derive(Clone, Copy)]
pub struct FwConsts {
    pub cal_samples: usize,
    pub cal_timeout_us: u32,
    pub recharge_unfenced: bool,
    pub initial_float_blocks: u32,
    pub min_sample_cycles: u32,
    pub max_quiet_variation: u32,
    pub measurement_blocks: u32,
    pub capture_batch: usize,
    pub diode_drive_cap: u32,
    pub diode_drive_mv: u32,
}

impl FwConsts {
    pub fn load() -> Self {
        unsafe {
            Self {
                cal_samples: ir_const_calibration_samples() as usize,
                cal_timeout_us: ir_const_calibration_timeout_us(),
                recharge_unfenced: ir_const_recharge_unfenced() != 0,
                initial_float_blocks: ir_const_initial_float_blocks(),
                min_sample_cycles: ir_const_min_sample_cycles(),
                max_quiet_variation: ir_const_max_quiet_variation(),
                measurement_blocks: ir_const_measurement_blocks(),
                capture_batch: ir_const_capture_batch() as usize,
                diode_drive_cap: ir_const_diode_drive_cap(),
                diode_drive_mv: ir_const_diode_drive_mv(),
            }
        }
    }
}
