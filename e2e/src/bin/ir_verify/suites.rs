//! Cliff table, compact sweep + torture, widened dual falsifier, Profile B
//! Sealed Holdout, 10 s continuous quiet FAR, FS/SF diode Monte Carlo, and
//! 3-corner Assembly Lockstep (`esp32sim` `infrared_measure.S` vs `fast_measure_silicon`).

use crate::captures::check_hardware_enclosure;
use crate::ffi::{ir_diode_bias_state, Decoder, FwConsts};
use crate::runner::{
    calibrate_channel, drain_batch, emit_bytes, fill_payload, init_decoder_from_startup, run_pool,
    run_silicon_full, EnclosureStats, SweepJob,
};
use emu_core::bus::Bus;
use stickwalker_e2e::optics::PathModel;
use stickwalker_e2e::pad_physics::{
    fast_sin_turns, solve_diode_node_v, DiodeBiasWindow, HoldoutInterferer, InfraredCalibration,
    InfraredObservation, PadParams, PayloadMode, SiliconChannel, INFRARED_OBSERVATION_RECONFIGURE,
};
use stickwalker_e2e::Rig;
use std::fs;
use std::path::Path;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Mutex;

fn frand_u(seed: &mut u32) -> f64 {
    let mut x = *seed;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *seed = x;
    f64::from(x) / 4_294_967_296.0
}

/* =========================================================================
 * Suite 2b: Deterministic Structural Invariants (Tier 1 Hard 0-Fail)
 *   - Live RECONFIGURE transitions (12->0, 0->12, 12->8->12) [F1]
 *   - Quiet-startup -> post-TX PFM noise reserve [F2]
 *   - Short clean-tail (< 64 samples) startup calibration [F4]
 * ========================================================================= */

#[allow(clippy::too_many_arguments)]
fn test_reconfig_sequence(
    base: &SiliconChannel,
    fw: FwConsts,
    label: &str,
    pad: PadParams,
    start_amb: f64,
    post_amb: f64,
    start_blocks: u32,
    steps: &[u32],
    batch_len: usize,
) -> usize {
    let mut c = base.clone();
    c.pad = pad;
    c.ambient = start_amb;
    c.signal = 28.5;
    c.poll_noise_rms = 0.001;
    c.now = 10_000.0;
    c.last_v = pad.vdd_v;
    c.seed = 0x51a0_0001 ^ (start_blocks * 97);
    c.burst_seed = c.seed ^ 0x51a3_9c7d;
    c.cal_phase = true;
    c.recharge_unfenced = fw.recharge_unfenced;

    let mut cal = InfraredCalibration::new(start_blocks);
    cal.ready = true;
    if start_blocks > 0 {
        for k in 0..16 {
            let o = c.fast_measure_silicon(0, fw.min_sample_cycles, fw.measurement_blocks);
            cal.probe_dur[k] = o.duration;
            cal.probe_flt[k] = o.floating_cycles;
        }
        unsafe { crate::ffi::ir_cal_finish_probe(&mut cal) };
    }
    let startup: Vec<_> = (0..512)
        .map(|_| c.fast_measure_silicon(start_blocks, fw.min_sample_cycles, fw.measurement_blocks))
        .collect();
    let mut dec = init_decoder_from_startup(&cal, &startup);
    c.cal_phase = false;

    let mut live_cal = InfraredCalibration::new(start_blocks);
    live_cal.ready = true;
    let (mut pending_reconfig, mut pending_blocks) = (false, start_blocks);
    let mut cur_blocks = start_blocks;
    let mut batch = vec![InfraredObservation::default(); batch_len];
    let mut false_bytes = 0usize;
    let (mut rx, mut err) = (0usize, 0usize);

    // Exercise each window transition in a realistic multi-sample CPU0 drain batch
    // (matching infrared_esp32.c draining accumulated ring observations) with packet
    // traffic arriving ~24 samples after RECONFIGURE (inside the same 64-obs batch,
    // so stale direct_pulled or skipped reset_for_reacquire() bites immediately).
    c.ambient = post_amb;
    let bytes = fill_payload(32, PayloadMode::Prng, 0x3141_5926);
    for (si, &next_blocks) in steps.iter().enumerate() {
        cur_blocks = next_blocks;
        live_cal.floating_blocks = next_blocks;
        let is_last = si + 1 == steps.len();
        if is_last {
            let ts = c.now + 24.0 * 550.0;
            c.traffic_start = ts;
            emit_bytes(&mut c, &bytes, ts, 0.0);
        }
        let ts_u32 = (c.traffic_start.round() as i64) as u32;
        for slot in &mut batch {
            *slot = c.fast_measure_silicon(cur_blocks, fw.min_sample_cycles, fw.measurement_blocks);
        }
        batch[0].flags |= INFRARED_OBSERVATION_RECONFIGURE;
        drain_batch(&mut dec, &batch, &mut live_cal, &mut pending_reconfig, &mut pending_blocks, |_, b| {
            if is_last && (b.completed_cycle.wrapping_sub(ts_u32) as i32) >= 0 {
                if b.errors != 0 || rx >= bytes.len() || b.value != (bytes[rx] ^ 0xaa) { err += 1; }
                rx += 1;
            } else if b.errors == 0 {
                false_bytes += 1;
            }
        });
    }

    let ts_u32 = (c.traffic_start.round() as i64) as u32;
    let end = c.traffic_start + 32.0 * 10.0 * c.bit + 240_000.0;
    let mut rx_batch = vec![InfraredObservation::default(); fw.capture_batch];
    while c.now < end {
        for slot in &mut rx_batch {
            *slot = c.fast_measure_silicon(cur_blocks, fw.min_sample_cycles, fw.measurement_blocks);
        }
        drain_batch(&mut dec, &rx_batch, &mut live_cal, &mut pending_reconfig, &mut pending_blocks, |_, b| {
            if (b.completed_cycle.wrapping_sub(ts_u32) as i32) < 0 {
                if b.errors == 0 { false_bytes += 1; }
                return;
            }
            if b.errors != 0 || rx >= bytes.len() || b.value != (bytes[rx] ^ 0xaa) { err += 1; }
            rx += 1;
        });
    }
    let bad = false_bytes + err + rx.abs_diff(bytes.len());
    if bad != 0 {
        println!("  STRUCTURAL FAIL [{label}]: false={false_bytes} rx={rx}/{} err={err}", bytes.len());
        1
    } else {
        0
    }
}

pub fn run_structural_invariants(base: &SiliconChannel, fw: FwConsts) -> usize {
    let mut fails = 0usize;
    let slow_pad = PadParams { capacitance_pf: 48.0, r_pd_kohm: 75.0, trip_v: 1.05, ..PadParams::default() };
    // F1a: 12 -> 0 (entering direct-pulled in a 64-obs drain batch must NOT misclassify
    // quiet direct-pulled observations as saturated floating flashes).
    fails += test_reconfig_sequence(base, fw, "reconfig-12-to-0", slow_pad, 10.0, 0.2, 12, &[0], 64);
    // F1b: 0 -> 12 (leaving direct-pulled from bright room to dark must reset_for_reacquire
    // cleanly rather than skipping reset when consume() pre-clears direct_pulled).
    fails += test_reconfig_sequence(base, fw, "reconfig-0-to-12", PadParams::default(), 25.0, 1.5, 0, &[12], 64);
    // F1c: non-zero step changes (12 -> 8 -> 12) across ambient transitions.
    fails += test_reconfig_sequence(base, fw, "reconfig-12-to-8-to-12", PadParams::default(), 20.0, 1.5, 12, &[8, 12], 32);

    // F2: Silent/quiet startup (0 mV) on a slow high-trip pad followed by realistic post-TX
    // bipolar PFM (35 mV) + rail noise (2.5 mV) must not emit false bytes before packet arrival.
    {
        let mut c = base.clone();
        c.pad.capacitance_pf = 45.0; c.pad.r_pd_kohm = 80.0; c.pad.trip_v = 1.85;
        c.ambient = 1.5; c.signal = 28.5; c.poll_noise_rms = 0.0; c.pfm_spike_v = 0.0;
        c.now = 10_000.0; c.last_v = c.pad.vdd_v; c.seed = 0xf200_1234; c.burst_seed = 0xf200_5678;
        c.cal_phase = true; c.recharge_unfenced = fw.recharge_unfenced;
        let (cal, startup) = calibrate_channel(&mut c, fw);
        let mut dec = init_decoder_from_startup(&cal, &startup);
        c.cal_phase = false;
        c.poll_noise_rms = 0.0025; c.pfm_spike_v = 0.035;
        let bytes = fill_payload(48, PayloadMode::Prng, 0xf200);
        let ts = c.now + 480_000.0; // 2 ms of noisy quiet pre-packet (must not emit false starts!)
        emit_bytes(&mut c, &bytes, ts, 0.0);
        let end = ts + 48.0 * 10.0 * c.bit + 240_000.0;
        let ts_u32 = (ts.round() as i64) as u32;
        let mut live_cal = InfraredCalibration::new(cal.floating_blocks);
        live_cal.ready = true;
        let (mut pr, mut pb) = (false, cal.floating_blocks);
        let mut batch = vec![InfraredObservation::default(); fw.capture_batch];
        let (mut false_pre, mut rx, mut err) = (0usize, 0usize, 0usize);
        while c.now < end {
            for slot in &mut batch {
                *slot = c.fast_measure_silicon(cal.floating_blocks, fw.min_sample_cycles, fw.measurement_blocks);
            }
            drain_batch(&mut dec, &batch, &mut live_cal, &mut pr, &mut pb, |_, b| {
                if (b.completed_cycle.wrapping_sub(ts_u32) as i32) < 0 {
                    if b.errors == 0 { false_pre += 1; }
                    return;
                }
                if b.errors != 0 || rx >= bytes.len() || b.value != (bytes[rx] ^ 0xaa) { err += 1; }
                rx += 1;
            });
        }
        if false_pre != 0 || err != 0 || rx != bytes.len() {
            println!("  STRUCTURAL FAIL [quiet-startup-to-post-tx-pfm]: false_pre={false_pre} rx={rx}/{} err={err}", bytes.len());
            fails += 1;
        }
    }

    // F4: Short clean startup tail (32 obs after a late flag) on a bus-stalling ambient channel
    // must still calibrate r_pd via the 2-point probe instead of returning uncalibrated (r_pd=0).
    {
        let mut c = base.clone();
        c.ambient = 15.0; c.signal = 12.0; c.poll_noise_rms = 0.0015; c.bursty_stalls = true;
        c.now = 10_000.0; c.last_v = c.pad.vdd_v; c.seed = 0xf400_9876; c.burst_seed = 0xf400_5432;
        c.cal_phase = true; c.recharge_unfenced = fw.recharge_unfenced;
        let (cal, startup) = calibrate_channel(&mut c, fw);
        let short_tail = &startup[startup.len().saturating_sub(32)..];
        let mut dec = Decoder::new();
        dec.set_pad_probe(cal.floating_blocks, cal.probe_median_dur, cal.probe_median_flt);
        dec.measure_noise(short_tail);
        let mut pos = 0;
        while pos < short_tail.len() {
            let (n, got) = dec.consume(&short_tail[pos..]);
            if n == 0 && got.is_none() { break; }
            pos += n;
        }
        dec.rearm();
        c.cal_phase = false;
        let bytes = fill_payload(32, PayloadMode::Prng, 0xf400);
        let ts = c.now + 80_000.0;
        emit_bytes(&mut c, &bytes, ts, 0.0);
        let end = ts + 32.0 * 10.0 * c.bit + 240_000.0;
        let ts_u32 = (ts.round() as i64) as u32;
        let mut batch = vec![InfraredObservation::default(); fw.capture_batch];
        let (mut false_pre, mut rx, mut err) = (0usize, 0usize, 0usize);
        while c.now < end {
            for slot in &mut batch {
                *slot = c.fast_measure_silicon(cal.floating_blocks, fw.min_sample_cycles, fw.measurement_blocks);
            }
            let mut p = 0;
            while p < batch.len() {
                let (n, got) = dec.consume(&batch[p..]);
                if let Some(b) = got {
                    if (b.completed_cycle.wrapping_sub(ts_u32) as i32) < 0 {
                        if b.errors == 0 { false_pre += 1; }
                    } else {
                        if b.errors != 0 || rx >= bytes.len() || b.value != (bytes[rx] ^ 0xaa) { err += 1; }
                        rx += 1;
                    }
                }
                if n == 0 && got.is_none() { break; }
                p += n;
            }
        }
        if false_pre != 0 || err != 0 || rx != bytes.len() {
            println!("  STRUCTURAL FAIL [short-tail-cal-32obs]: false_pre={false_pre} rx={rx}/{} err={err}", bytes.len());
            fails += 1;
        }
    }

    println!("=== 2b. Structural Invariants (RECONFIGURE / Quiet-Startup Reserve / Short-Tail Cal): 5 cases, {fails} failed ===");
    fails
}

/* =========================================================================
 * Suite 2c: Fast Physics Mechanism Sweeps (Tier 1 Hard 0-Fail)
 *   1. 32-phase split-START onset sweep (+ noise-blip-before-START) at fleet corners
 *   2. Clean-link q_v_allow settling across 20 turns (dark-offset check)
 *   3. Multi-turn post-TX PFM recovery across 25 short turns (no-ratchet check)
 * ========================================================================= */

/// docs/infrared-requirements.md: the clock limits, 115.2 kbit/s +-0.87% [IrDA Table 2].
pub const BIT_LO: f64 = 2065.2;
pub const BIT_HI: f64 = 2101.5;

/// The fastest change the requirements allow ambient light: 25% over 12.5 ms
/// (and 15% over 0.5 ms, which a geometric ramp that meets this also meets).
pub fn slow_ramp_cycles(from: f64, to: f64) -> f64 {
    12.5 * 240_000.0 * (to / from).ln().abs() / 1.25f64.ln()
}

fn slow_ramp(c: &SiliconChannel) -> bool {
    c.ramp_cycles > 0.0 && c.ramp_cycles >= slow_ramp_cycles(c.startup_ambient, c.ambient) * 0.999
}

/// Whether a channel lies inside what docs/infrared-requirements.md asks the
/// receiver to handle. Cases outside it are telemetry: run, printed, never gating.
pub fn in_requirements(c: &SiliconChannel) -> bool {
    let receiving = c.signal > 0.0 && !c.check_no_false_only;
    let p = &c.pad;
    // A BPV10NF plugged straight in: 9-30 pF; trip within the S3's V_IL..V_IH.
    let pad = (9.0..=30.0).contains(&p.capacitance_pf) && (0.82..=2.48).contains(&p.trip_v)
        && c.pulse_edge_cycles == 0.0;
    // A peer built to IrDA SIR, up to 500 mW/cm^2, with the measured tail.
    let wire = !receiving
        || ((BIT_LO..=BIT_HI).contains(&c.bit) && (337.9..=535.1).contains(&c.width)
            && c.signal <= 30_000.0 && (c.tail1 == 0.0 || (c.tail1 <= 0.1701 && c.tau1 <= 300.1))
            && c.tail2 == 0.0 && c.power_law_tail_share == 0.0);
    // Rooms: no LED or screen PWM, fluorescent at IrDA's level (x10), no instant steps.
    // Sunlight up to the 160 uA gate.
    let room = c.ambient <= 160.0 && c.pwm_ua == 0.0 && c.cfl_pp_ua <= 0.2 && !c.mid_packet_step
        && !(c.use_startup_ambient && c.startup_ambient != c.ambient && !slow_ramp(c))
        && !matches!(c.holdout, HoldoutInterferer::TriacDimmer { .. });
    // Remote controls: an IrDA receiver and UART like the peers' frame a carrier's
    // pulses as bytes (56 kHz puts one every two bit slots) and the packet checksum
    // discards them, so the bytes a remote makes are telemetry. A packet after the
    // burst must decode. Face sensors flash for longer than a byte and must make
    // no false byte; receiving through them is not asked.
    let remote = c.tv_remote_ua > 0.0
        || matches!(c.holdout, HoldoutInterferer::RemoteRc5 { .. } | HoldoutInterferer::RemoteSonySirc { .. }
            | HoldoutInterferer::Remote56k25 { .. });
    let remote_ok = !remote || receiving;
    pad && wire && room && remote_ok && !(c.faceid_ua > 0.0 && receiving)
}

pub fn run_mechanism_sweeps(base: &SiliconChannel, fw: FwConsts) -> usize {
    let mut fails = 0usize;

    // 1. 32-phase split-START sweep + adversarial noise-blip-before-START.
    // Tests both 1st byte after idle and a 16-byte packet of shift-prone bytes
    // across evenly spaced onset phases spanning a full sample period.
    const TRICKY: [u8; 16] = [
        0x36, 0xd4, 0xcc, 0x25, 0xaa, 0x55, 0x00, 0xfe,
        0x80, 0x01, 0x18, 0xb4, 0x66, 0x14, 0x7e, 0x9c,
    ];
    let slow_low = PadParams {
        capacitance_pf: 50.0, r_pd_kohm: 80.0, r_pu_kohm: 80.0,
        trip_v: 0.85, ..base.pad
    };
    let high_trip = PadParams {
        capacitance_pf: 19.0, r_pd_kohm: 45.0, r_pu_kohm: 45.0,
        trip_v: 2.475, hyst_v: 0.10, ..base.pad
    };
    struct PhaseSpec<'a> {
        name: &'a str,
        pad: PadParams,
        amb: f64,
        sig: f64,
        bit: f64,
        span_cyc: f64,
        phases: usize,
        gap_us: f64,
        post_tx_pfm_v: f64,
        pfm_spike_v: f64,
        pwm_hz: f64,
        pwm_ua: f64,
    }
    let specs = [
        PhaseSpec { name: "slow-low -1.5% gap30", pad: slow_low, amb: 0.2, sig: 28.5, bit: BIT_LO, span_cyc: 1000.0, phases: 32, gap_us: 30.0, post_tx_pfm_v: 0.015, pfm_spike_v: 0.0, pwm_hz: 0.0, pwm_ua: 0.0 },
        PhaseSpec { name: "slow-low +1.5% gap30", pad: slow_low, amb: 0.2, sig: 28.5, bit: BIT_HI, span_cyc: 1000.0, phases: 32, gap_us: 30.0, post_tx_pfm_v: 0.015, pfm_spike_v: 0.0, pwm_hz: 0.0, pwm_ua: 0.0 },
        PhaseSpec { name: "slow-low -1.5% noise20mV", pad: slow_low, amb: 0.2, sig: 28.5, bit: BIT_LO, span_cyc: 1000.0, phases: 32, gap_us: 30.0, post_tx_pfm_v: 0.0, pfm_spike_v: 0.020, pwm_hz: 0.0, pwm_ua: 0.0 },
        PhaseSpec { name: "weak -1.5%", pad: base.pad, amb: 1.5, sig: 4.0, bit: BIT_LO, span_cyc: 650.0, phases: 32, gap_us: 0.0, post_tx_pfm_v: 0.015, pfm_spike_v: 0.0, pwm_hz: 0.0, pwm_ua: 0.0 },
        PhaseSpec { name: "weak +1.5%", pad: base.pad, amb: 1.5, sig: 4.0, bit: BIT_HI, span_cyc: 650.0, phases: 32, gap_us: 0.0, post_tx_pfm_v: 0.015, pfm_spike_v: 0.0, pwm_hz: 0.0, pwm_ua: 0.0 },
        PhaseSpec { name: "weak noise20mV", pad: base.pad, amb: 1.5, sig: 4.5, bit: 2083.3, span_cyc: 650.0, phases: 32, gap_us: 0.0, post_tx_pfm_v: 0.0, pfm_spike_v: 0.020, pwm_hz: 0.0, pwm_ua: 0.0 },
        PhaseSpec { name: "pwm-room 1kHz 4uA", pad: base.pad, amb: 2.0, sig: 28.5, bit: 2083.3, span_cyc: 650.0, phases: 16, gap_us: 30.0, post_tx_pfm_v: 0.0, pfm_spike_v: 0.0, pwm_hz: 1000.0, pwm_ua: 4.0 },
        PhaseSpec { name: "high-trip 2.475V", pad: high_trip, amb: 1.5, sig: 12.0, bit: BIT_LO, span_cyc: 650.0, phases: 16, gap_us: 0.0, post_tx_pfm_v: 0.015, pfm_spike_v: 0.0, pwm_hz: 0.0, pwm_ua: 0.0 },
    ];
    let mut split_fails = 0usize;
    let mut split_cases = 0usize;
    for (si, sp) in specs.iter().enumerate() {
        let mut c0 = base.clone();
        c0.pad = sp.pad;
        c0.ambient = sp.amb;
        c0.signal = sp.sig;
        c0.bit = sp.bit;
        c0.inter_byte_gap_us = sp.gap_us;
        c0.post_tx_pfm_v = sp.post_tx_pfm_v;
        c0.pfm_spike_v = sp.pfm_spike_v;
        c0.pwm_hz = sp.pwm_hz;
        c0.pwm_ua = sp.pwm_ua;
        c0.pwm_duty = 0.5;
        c0.poll_noise_rms = 0.001;
        c0.now = 10_000.0;
        c0.last_v = sp.pad.vdd_v;
        c0.seed = 0x2c00_0001 ^ (si as u32 * 0x9e37);
        c0.burst_seed = c0.seed ^ 0x51a3_9c7d;
        c0.cal_phase = true;
        c0.recharge_unfenced = fw.recharge_unfenced;
        let (cal, startup) = calibrate_channel(&mut c0, fw);
        let mut dec = init_decoder_from_startup(&cal, &startup);
        c0.cal_phase = false;
        let mut live_cal = cal;
        let (mut pending_reconfig, mut pending_blocks) = (false, cal.floating_blocks);
        let mut cur_blocks = cal.floating_blocks;
        let mut batch = vec![InfraredObservation::default(); fw.capture_batch];
        let mut spec_fails = 0usize;
        let mut first_fail: Option<(usize, usize, usize, usize, u32)> = None;

        for ph in 0..sp.phases {
            split_cases += 1;
            let phase_off = (ph as f64 / sp.phases as f64) * sp.span_cyc;
            let mut bflag = stickwalker_e2e::pad_physics::INFRARED_OBSERVATION_REARM;
            if pending_reconfig {
                cur_blocks = pending_blocks;
                bflag |= INFRARED_OBSERVATION_RECONFIGURE;
                pending_reconfig = false;
            }
            if sp.post_tx_pfm_v > 0.0 {
                c0.tx_end_cycle = c0.now;
            }
            // Run a realistic 2.5 ms quiet turnaround + exact phase offset before packet.
            let ts = c0.now + 2_500.0 * 240.0 + phase_off;
            c0.pulses.clear();
            c0.cursor = 0;
            c0.traffic_start = ts;
            // Rotate TRICKY per phase so every shift-prone byte is tested both at
            // byte 0 after idle and mid-packet across the full sample period.
            let expected: Vec<u8> = (0..TRICKY.len()).map(|i| TRICKY[(i + ph) % TRICKY.len()]).collect();
            let payload: Vec<u8> = expected.iter().map(|&b| b ^ 0xaa).collect();
            emit_bytes(&mut c0, &payload, ts, 0.0);
            let ts_u32 = (ts.round() as i64) as u32;
            let end = ts + payload.len() as f64 * (10.0 * sp.bit + sp.gap_us * 240.0) + 120_000.0;
            let (mut rx, mut err, mut silent_wrong, mut pre_false) = (0usize, 0usize, 0usize, 0usize);
            while c0.now < end {
                for slot in &mut batch {
                    *slot = c0.fast_measure_silicon(cur_blocks, fw.min_sample_cycles, fw.measurement_blocks);
                }
                batch[0].flags |= bflag;
                bflag = 0;
                drain_batch(&mut dec, &batch, &mut live_cal, &mut pending_reconfig, &mut pending_blocks, |_, b| {
                    if (b.completed_cycle.wrapping_sub(ts_u32) as i32) < 0 {
                        if b.errors == 0 { pre_false += 1; }
                    } else {
                        if b.errors != 0 {
                            err += 1;
                        } else if rx >= expected.len() || b.value != expected[rx] {
                            silent_wrong += 1;
                            err += 1;
                        }
                        rx += 1;
                    }
                });
            }
            if pre_false != 0 || err != 0 || rx != expected.len() {
                spec_fails += 1;
                if first_fail.is_none() {
                    first_fail = Some((ph, rx, err, silent_wrong, pre_false as u32));
                }
            }
        }
        if spec_fails != 0 {
            let gated = in_requirements(&c0);
            if gated { split_fails += 1; }
            let (ph, rx, err, sw, pf) = first_fail.unwrap();
            println!("  SWEEP {3} [split-START {0}]: {spec_fails}/{1} phases failed (first ph={ph}: rx={rx}/16 err={err} silent={sw} pre_false={pf} eff_q_v={2})", sp.name, sp.phases, dec.q_v_allow(), if gated { "FAIL" } else { "TELEMETRY" });
        }
    }
    fails += split_fails;

    // 2. Clean-link q_v_allow settling (dark-offset check).
    // On a zero-voltage-noise channel with realistic APB loop stalls, q_v_allow
    // must settle within <= 64 of startup (and never spike > startup + 128) across
    // 20 turns (~80 ms cumulative quiet).
    let settle_corners = [
        ("weak-clean", base.pad, 1.5, 4.0),
        ("daylight-clean", base.pad, 160.0, 80.0),
        ("slow-low-clean", slow_low, 0.2, 28.5),
    ];
    let mut settle_fails = 0usize;
    for (ci, &(name, pad, amb, sig)) in settle_corners.iter().enumerate() {
        let mut c = base.clone();
        c.pad = pad; c.ambient = amb; c.signal = sig;
        c.poll_noise_rms = 0.0; c.pink_noise_rms = 0.0; c.ripple_v = 0.0;
        c.pfm_spike_v = 0.0; c.post_tx_pfm_v = 0.0; c.poisson_pfm_v = 0.0;
        c.now = 10_000.0; c.last_v = pad.vdd_v;
        c.seed = 0x2c20_0001 + ci as u32 * 97;
        c.burst_seed = c.seed ^ 0x51a3_9c7d;
        c.cal_phase = true; c.recharge_unfenced = fw.recharge_unfenced;
        let (cal, startup) = calibrate_channel(&mut c, fw);
        let mut dec = init_decoder_from_startup(&cal, &startup);
        let qv_start = dec.q_v_allow();
        c.cal_phase = false;
        let mut live_cal = cal;
        let (mut pending_reconfig, mut pending_blocks) = (false, cal.floating_blocks);
        let mut cur_blocks = cal.floating_blocks;
        let mut batch = vec![InfraredObservation::default(); fw.capture_batch];
        let mut qv_max = qv_start;
        let mut rx_err = 0usize;
        for turn in 0..20u32 {
            let mut bflag = stickwalker_e2e::pad_physics::INFRARED_OBSERVATION_REARM;
            if pending_reconfig {
                cur_blocks = pending_blocks;
                bflag |= INFRARED_OBSERVATION_RECONFIGURE;
                pending_reconfig = false;
            }
            let bytes = fill_payload(32, PayloadMode::Prng, 0x4000 + turn);
            let ts = c.now + 2_000.0 * 240.0;
            c.pulses.clear(); c.cursor = 0; c.traffic_start = ts;
            emit_bytes(&mut c, &bytes, ts, 0.0);
            let ts_u32 = (ts.round() as i64) as u32;
            let end = ts + 32.0 * 10.0 * c.bit + 2_000.0 * 240.0;
            let mut rx = 0usize;
            // IR_SETTLE_DUMP=dir/ writes each turn as an IR_DUMP file (e2e/ir_replay.py).
            let mut dump = std::env::var("IR_SETTLE_DUMP").ok().map(|p| {
                use std::io::Write as _;
                let mut log = std::io::BufWriter::new(std::fs::File::create(format!("{p}{name}-{turn:02}.txt")).unwrap());
                for p in &c.pulses { let _ = writeln!(log, "P {} {} {}", p.on, p.off, p.peak_ua); }
                let _ = writeln!(log, "C blocks={} probe_dur={} probe_flt={}", cal.floating_blocks, cal.probe_median_dur, cal.probe_median_flt);
                let _ = writeln!(log, "T {} {} {}", ts, c.bit, bytes.len());
                for b in &bytes { let _ = write!(log, "{b:02x}"); }
                let _ = writeln!(log);
                let _ = writeln!(log, "V 0 0");
                let hex: String = dec.state().iter().map(|b| format!("{b:02x}")).collect();
                let _ = writeln!(log, "I {hex}");
                log
            });
            while c.now < end {
                for slot in &mut batch {
                    *slot = c.fast_measure_silicon(cur_blocks, fw.min_sample_cycles, fw.measurement_blocks);
                }
                batch[0].flags |= bflag; bflag = 0;
                if let Some(log) = dump.as_mut() {
                    use std::io::Write as _;
                    for o in &batch {
                        let _ = writeln!(log, "O {} {} {} {} {} {}", o.end_cycle, o.duration, o.floating_cycles, o.sample_gap_cycles, o.flags, o.floating_blocks);
                    }
                }
                drain_batch(&mut dec, &batch, &mut live_cal, &mut pending_reconfig, &mut pending_blocks, |d, b| {
                    if let Some(log) = dump.as_mut() {
                        use std::io::Write as _;
                        let _ = writeln!(log, "B {} {:02x} {}", b.completed_cycle, b.value, b.errors);
                    }
                    qv_max = qv_max.max(d.q_v_allow());
                    if (b.completed_cycle.wrapping_sub(ts_u32) as i32) >= 0 {
                        if b.errors != 0 || rx >= bytes.len() || b.value != (bytes[rx] ^ 0xaa) { rx_err += 1; }
                        rx += 1;
                    } else if b.errors == 0 {
                        rx_err += 1;
                    }
                });
                if let Some(log) = dump.as_mut() {
                    use std::io::Write as _;
                    let _ = writeln!(log, "D {:016x}", dec.digest());
                }
                qv_max = qv_max.max(dec.q_v_allow());
            }
            if rx != bytes.len() { rx_err += 1; }
        }
        let qv_end = dec.q_v_allow();
        let ok = rx_err == 0 && qv_end <= qv_start + 64 && qv_max <= qv_start + 128;
        println!(
            "  Clean-link settle [{name}]: {} (q_v: start={qv_start} max={qv_max} end={qv_end}, rx_err={rx_err})",
            if ok { "PASS" } else { "FAIL" }
        );
        if !ok { settle_fails += 1; }
    }
    // Also verify the estimator is not stuck at zero by injecting known sustained
    // 25 mV rail ripple on weak and confirming persistent q_v_allow settles into
    // the physically expected range (150..1800 charge units) with 0 decode errors.
    {
        let mut c = base.clone();
        c.ambient = 1.5; c.signal = 12.0; c.ripple_v = 0.025; c.poll_noise_rms = 0.002;
        c.now = 10_000.0; c.last_v = c.pad.vdd_v;
        c.seed = 0x2c29_0001; c.burst_seed = c.seed ^ 0x51a3_9c7d;
        c.cal_phase = true; c.recharge_unfenced = fw.recharge_unfenced;
        let (cal, startup) = calibrate_channel(&mut c, fw);
        let mut dec = init_decoder_from_startup(&cal, &startup);
        let qv_start = dec.q_v_allow();
        c.cal_phase = false;
        let mut live_cal = cal;
        let (mut pending_reconfig, mut pending_blocks) = (false, cal.floating_blocks);
        let cur_blocks = cal.floating_blocks;
        let mut batch = vec![InfraredObservation::default(); fw.capture_batch];
        let mut rx_err = 0usize;
        // Run 30 ms of sustained quiet ripple (> 8 ms post-rearm window) + 32-byte packet.
        let bytes = fill_payload(32, PayloadMode::Prng, 0x4999);
        let ts = c.now + 30_000.0 * 240.0;
        c.pulses.clear(); c.cursor = 0; c.traffic_start = ts;
        emit_bytes(&mut c, &bytes, ts, 0.0);
        let ts_u32 = (ts.round() as i64) as u32;
        let end = ts + 32.0 * 10.0 * c.bit + 2_000.0 * 240.0;
        let mut rx = 0usize;
        while c.now < end {
            for slot in &mut batch {
                *slot = c.fast_measure_silicon(cur_blocks, fw.min_sample_cycles, fw.measurement_blocks);
            }
            drain_batch(&mut dec, &batch, &mut live_cal, &mut pending_reconfig, &mut pending_blocks, |_, b| {
                if (b.completed_cycle.wrapping_sub(ts_u32) as i32) >= 0 {
                    if b.errors != 0 || rx >= bytes.len() || b.value != (bytes[rx] ^ 0xaa) { rx_err += 1; }
                    rx += 1;
                } else if b.errors == 0 {
                    rx_err += 1;
                }
            });
        }
        if rx != bytes.len() { rx_err += 1; }
        let qv_end = dec.q_v_allow();
        // Physics prediction: 25 mV peak ripple on V_dd = 3.3 V with V_trip =
        // 1.55 V moves a reading's charge by up to 0.025 / (3.3 - 1.55) * 65536
        // = 936 either way. At 27.3 kHz (~14 readings a period) the background
        // cannot follow it, so the quiet line's 99.9th percentile is the whole
        // amplitude, and the floor clears it twice over plus 512 (floor_of() in
        // infrared_decoder.c): 2 * 936 + 512 = 2384. The 2 mV of poll noise adds
        // ~230 at its own tail; a background following part of the swing takes
        // some away: [1900..2700].
        let ok = rx_err == 0 && (1900..=2700).contains(&qv_end);
        println!(
            "  Known-noise settle [weak-25mV-ripple]: {} (q_v: start={qv_start} end={qv_end} expected~2384 [1900..2700], rx_err={rx_err})",
            if ok { "PASS" } else { "FAIL" }
        );
        if !ok { settle_fails += 1; }
    }
    fails += settle_fails;

    // 3. Multi-turn post-TX PFM recovery (no-ratchet check).
    // Inject a 25 mV post-TX PFM burst on turn 2 only, then verify effective q_v
    // actually rises on turn 2 (>= 100, proving the transient is observed),
    // drops back <= 64 by turn 17 (~45 ms cumulative quiet), and weak 3.8 uA
    // packets decode cleanly across turns 5..25.
    let mut rec_fails = 0usize;
    {
        // The same channel without the burst is the control: quiet read-boundary jitter is
        // real noise the allowance may track, so "recovered" means back to the control's level.
        let run = |burst: bool| -> (i32, i32, i32, i32, usize, usize) {
            let mut c = base.clone();
            c.ambient = 1.5; c.signal = 3.8; c.poll_noise_rms = 0.0005;
            c.now = 10_000.0; c.last_v = c.pad.vdd_v;
            c.seed = 0x2c30_0001; c.burst_seed = c.seed ^ 0x51a3_9c7d;
            c.cal_phase = true; c.recharge_unfenced = fw.recharge_unfenced;
            let (cal, startup) = calibrate_channel(&mut c, fw);
            let mut dec = init_decoder_from_startup(&cal, &startup);
            c.cal_phase = false;
            let mut live_cal = cal;
            let (mut pending_reconfig, mut pending_blocks) = (false, cal.floating_blocks);
            let mut cur_blocks = cal.floating_blocks;
            let mut batch = vec![InfraredObservation::default(); fw.capture_batch];
            let (mut eff_peak, mut eff_turn17, mut pre_false_t2, mut late_err) = (0i32, 0i32, 0usize, 0usize);
            for turn in 0..25u32 {
                let mut bflag = stickwalker_e2e::pad_physics::INFRARED_OBSERVATION_REARM;
                if pending_reconfig {
                    cur_blocks = pending_blocks;
                    bflag |= INFRARED_OBSERVATION_RECONFIGURE;
                    pending_reconfig = false;
                }
                if burst && turn == 2 {
                    c.post_tx_pfm_v = 0.025;
                    c.tx_end_cycle = c.now;
                } else {
                    c.post_tx_pfm_v = 0.0;
                }
                let bytes = fill_payload(32, PayloadMode::Prng, 0x5000 + turn);
                let ts = c.now + 1_500.0 * 240.0;
                c.pulses.clear(); c.cursor = 0; c.traffic_start = ts;
                emit_bytes(&mut c, &bytes, ts, 0.0);
                let ts_u32 = (ts.round() as i64) as u32;
                let end = ts + 32.0 * 10.0 * c.bit + 1_500.0 * 240.0;
                let mut rx = 0usize;
                while c.now < end {
                    for slot in &mut batch {
                        *slot = c.fast_measure_silicon(cur_blocks, fw.min_sample_cycles, fw.measurement_blocks);
                    }
                    batch[0].flags |= bflag; bflag = 0;
                    drain_batch(&mut dec, &batch, &mut live_cal, &mut pending_reconfig, &mut pending_blocks, |d, b| {
                        eff_peak = eff_peak.max(d.q_v_allow());
                        if (b.completed_cycle.wrapping_sub(ts_u32) as i32) < 0 {
                            if turn == 2 && b.errors == 0 { pre_false_t2 += 1; }
                        } else {
                            if turn >= 5 && (b.errors != 0 || rx >= bytes.len() || b.value != (bytes[rx] ^ 0xaa)) {
                                late_err += 1;
                            }
                            rx += 1;
                        }
                    });
                    eff_peak = eff_peak.max(dec.q_v_allow());
                }
                if turn >= 5 && rx != bytes.len() { late_err += 1; }
                if turn == 17 { eff_turn17 = dec.q_v_allow(); }
            }
            (eff_peak, eff_turn17, dec.q_v_allow(), dec.q_v_allow(), pre_false_t2, late_err)
        };
        let (eff_peak, eff_turn17, eff_end, persist_end, pre_false_t2, late_err) = run(true);
        let (ctl_peak, ctl_t17, _, ctl_persist, _, _) = run(false);
        // Whether the spikes land on crossing reads depends on the stream; when the burst never
        // lifts the allowance above the control's, there is nothing to ratchet on this stream.
        let observed = eff_peak >= ctl_peak + 100;
        let recovered = eff_turn17 <= ctl_t17 + 64 && persist_end <= ctl_persist + 64;
        let ok = pre_false_t2 == 0 && late_err == 0 && (!observed || recovered);
        println!(
            "  Post-TX PFM recovery [weak 3.8uA, 25 turns]: {} (eff_peak={eff_peak} control_peak={ctl_peak} eff_t17={eff_turn17} control_t17={ctl_t17} eff_end={eff_end} persist_end={persist_end} pre_false_t2={pre_false_t2} late_err={late_err})",
            if !ok { "FAIL" } else if observed { "PASS" } else { "PASS (burst not observed on this stream)" }
        );
        if !ok { rec_fails += 1; }
    }
    // 4. Short-turn persistent noise check: verify persistent 20 mV PFM across
    // 15 short turns (< 8 ms quiet per turn) produces 0 pre-traffic false bytes
    // and 0 decode errors even while q_v_rearm resets on every rearm().
    {
        let mut c = base.clone();
        c.ambient = 1.5; c.signal = 12.0; c.pfm_spike_v = 0.020; c.poll_noise_rms = 0.002;
        c.now = 10_000.0; c.last_v = c.pad.vdd_v;
        c.seed = 0x2c40_0001; c.burst_seed = c.seed ^ 0x51a3_9c7d;
        c.cal_phase = true; c.recharge_unfenced = fw.recharge_unfenced;
        let (cal, startup) = calibrate_channel(&mut c, fw);
        let mut dec = init_decoder_from_startup(&cal, &startup);
        c.cal_phase = false;
        let mut live_cal = cal;
        let (mut pending_reconfig, mut pending_blocks) = (false, cal.floating_blocks);
        let mut cur_blocks = cal.floating_blocks;
        let mut batch = vec![InfraredObservation::default(); fw.capture_batch];
        let (mut pre_false, mut rx_err) = (0usize, 0usize);
        for turn in 0..15u32 {
            let mut bflag = stickwalker_e2e::pad_physics::INFRARED_OBSERVATION_REARM;
            if pending_reconfig {
                cur_blocks = pending_blocks;
                bflag |= INFRARED_OBSERVATION_RECONFIGURE;
                pending_reconfig = false;
            }
            let bytes = fill_payload(16, PayloadMode::Prng, 0x6000 + turn);
            let ts = c.now + 2_000.0 * 240.0;
            c.pulses.clear(); c.cursor = 0; c.traffic_start = ts;
            emit_bytes(&mut c, &bytes, ts, 0.0);
            let ts_u32 = (ts.round() as i64) as u32;
            let end = ts + 16.0 * 10.0 * c.bit + 2_000.0 * 240.0;
            let mut rx = 0usize;
            while c.now < end {
                for slot in &mut batch {
                    *slot = c.fast_measure_silicon(cur_blocks, fw.min_sample_cycles, fw.measurement_blocks);
                }
                batch[0].flags |= bflag; bflag = 0;
                drain_batch(&mut dec, &batch, &mut live_cal, &mut pending_reconfig, &mut pending_blocks, |_, b| {
                    if (b.completed_cycle.wrapping_sub(ts_u32) as i32) < 0 {
                        if b.errors == 0 { pre_false += 1; }
                    } else {
                        if b.errors != 0 || rx >= bytes.len() || b.value != (bytes[rx] ^ 0xaa) { rx_err += 1; }
                        rx += 1;
                    }
                });
            }
            if rx != bytes.len() { rx_err += 1; }
        }
        let ok = pre_false == 0 && rx_err == 0;
        println!(
            "  Short-turn persistent noise [weak 20mV PFM, 15x4ms turns]: {} (pre_false={pre_false} rx_err={rx_err} eff_end={} persist_end={})",
            if ok { "PASS" } else { "FAIL" }, dec.q_v_allow(), dec.q_v_allow()
        );
        if !ok { rec_fails += 1; }
    }
    fails += rec_fails;

    println!(
        "=== 2c. Physics Mechanism Sweeps: split_start={split_fails}/{} ({split_cases} phase runs) | settle={settle_fails}/4 | recovery={rec_fails}/2 ===",
        specs.len()
    );
    fails
}

/* =========================================================================
 * Suite 3: Operating Cliff & Margin Table
 * ========================================================================= */

fn passes_4phase(ch: &SiliconChannel, len: usize, fw: FwConsts) -> bool {
    (0..4u32).all(|p| {
        let mut r = ch.clone();
        r.seed = 0x7711_2233u32.wrapping_add(p * 997);
        run_silicon_full(r, len, fw, None).errors == 0
    })
}

fn bin_search(
    base: &SiliconChannel, mut lo: f64, mut hi: f64, iters: usize, find_min: bool,
    set_val: impl Fn(&mut SiliconChannel, f64), fw: FwConsts,
) -> f64 {
    let mut t = base.clone();
    set_val(&mut t, if find_min { hi } else { lo });
    if !passes_4phase(&t, 48, fw) { return if find_min { hi * 99.0 } else { -1.0 }; }
    for _ in 0..iters {
        let mid = 0.5 * (lo + hi);
        let mut t = base.clone();
        set_val(&mut t, mid);
        if passes_4phase(&t, 48, fw) == find_min { hi = mid; } else { lo = mid; }
    }
    if find_min { hi } else { lo }
}

pub fn run_cliff_table(base: &SiliconChannel, fw: FwConsts, quick: bool) -> usize {
    println!(
        "=== 3. Operating Cliff & Margin {} (hard gates on physics/user floors) ===",
        if quick { "Physics Floors (quick)" } else { "Full Telemetry" }
    );
    // Option<(threshold, is_upper_bound)>: None => telemetry only; Some => physics/user contract floor.
    type Spec = (&'static str, f64, f64, usize, bool, Option<(f64, bool)>, Box<dyn Fn(&mut SiliconChannel) + Sync>, Box<dyn Fn(&mut SiliconChannel, f64) + Sync>);
    let specs: Vec<Spec> = vec![
        ("I_sig_min dark", 1.0, 25.0, 10, true, Some((4.0, true)), Box::new(|c| c.ambient = 0.1), Box::new(|c, v| c.signal = v)),
        ("I_sig_min room", 1.0, 25.0, 10, true, Some((4.0, true)), Box::new(|c| c.ambient = 1.5), Box::new(|c, v| c.signal = v)),
        ("I_sig_min lowTrip(0.825V)", 1.0, 40.0, 10, true, Some((4.5, true)), Box::new(|c| c.pad.trip_v = 0.825), Box::new(|c, v| c.signal = v)),
        ("I_sig_min highTrip(2.475V)", 1.0, 40.0, 10, true, Some((6.0, true)), Box::new(|c| c.pad.trip_v = 2.475), Box::new(|c, v| c.signal = v)),
        ("I_sig_min slowPad", 1.0, 60.0, 10, true, None, Box::new(|c| { c.pad.capacitance_pf = 50.0; c.pad.r_pd_kohm = 80.0; c.pad.trip_v = 1.10; }), Box::new(|c, v| c.signal = v)),
        ("I_sig_min highC", 1.0, 100.0, 10, true, None, Box::new(|c| { c.pad.capacitance_pf = 80.0; c.pad.r_pd_kohm = 60.0; c.pad.trip_v = 1.20; }), Box::new(|c, v| c.signal = v)),
        // A dimmed filament lamp flickers fully at 120 Hz (docs/infrared-requirements.md).
        ("I_sig_min 20+40pp120Hz", 1.0, 120.0, 10, true, Some((4.0, true)), Box::new(|c| { c.ambient = 20.0; c.flicker_pp_ua = 40.0; }), Box::new(|c, v| c.signal = v)),
        ("I_sig_min day160", 5.0, 200.0, 10, true, Some((30.0, true)), Box::new(|c| c.ambient = 160.0), Box::new(|c, v| c.signal = v)),
        ("I_amb_max @60uA", 1.0, 400.0, 10, false, None, Box::new(|c| c.signal = 60.0), Box::new(|c, v| c.ambient = v)),
        ("I_amb_max @200uA", 1.0, 600.0, 10, false, None, Box::new(|c| c.signal = 200.0), Box::new(|c, v| c.ambient = v)),
        ("V_noise_mV @10uA", 0.0, 30.0, 10, false, None, Box::new(|c| c.signal = 10.0), Box::new(|c, v| c.poll_noise_rms = v * 1e-3)),
        ("V_noise_mV @28.5uA", 0.0, 60.0, 10, false, None, Box::new(|c| c.signal = 28.5), Box::new(|c, v| c.poll_noise_rms = v * 1e-3)),
        ("PWM_max 1kHz(25%)", 0.0, 30.0, 10, false, None, Box::new(|c| { c.pwm_hz = 1000.0; c.pwm_duty = 0.25; }), Box::new(|c, v| c.pwm_ua = v)),
        ("PWM_max 1kHz(80%)", 0.0, 30.0, 10, false, None, Box::new(|c| { c.pwm_hz = 1000.0; c.pwm_duty = 0.80; }), Box::new(|c, v| c.pwm_ua = v)),
        ("PWM_max 10kHz(25%)", 0.0, 30.0, 10, false, None, Box::new(|c| { c.pwm_hz = 10_000.0; c.pwm_duty = 0.25; }), Box::new(|c, v| c.pwm_ua = v)),
        ("C_max linRC(@80k,1V)", 15.0, 120.0, 10, false, None, Box::new(|c| { c.pad.r_pd_kohm = 80.0; c.pad.trip_v = 1.0; c.pad.nmos_pulldown = false; }), Box::new(|c, v| c.pad.capacitance_pf = v)),
        ("C_max NMOS(@80k,1V)", 15.0, 140.0, 10, false, None, Box::new(|c| { c.pad.r_pd_kohm = 80.0; c.pad.trip_v = 1.0; c.pad.nmos_pulldown = true; }), Box::new(|c, v| c.pad.capacitance_pf = v)),
        ("Edge_jitter_max", 0.0, 200.0, 10, false, Some((135.0, false)), Box::new(|c| c.bit = BIT_HI), Box::new(|c, v| c.edge_jitter_cycles = v)),
        ("Width_min unsat", 100.0, 390.0, 9, true, Some((338.0, true)), Box::new(|_| {}), Box::new(|c, v| c.width = v)),
        ("Width_max unsat", 390.0, 1400.0, 9, false, Some((535.0, false)), Box::new(|_| {}), Box::new(|c, v| c.width = v)),
        ("Width_max sat500", 390.0, 1400.0, 9, false, Some((535.0, false)), Box::new(|c| { c.signal = 500.0; c.tail1 = 0.17; c.tau1 = 300.0; }), Box::new(|c, v| c.width = v)),
        ("Baud_0x55 -%", 0.0, 5.0, 9, false, Some((0.87, false)), Box::new(|c| c.payload_mode = PayloadMode::Byte0x55), Box::new(|c, p| c.bit = 2083.333 * (1.0 - p / 100.0))),
        ("Baud_0x55 +%", 0.0, 5.0, 9, false, Some((0.87, false)), Box::new(|c| c.payload_mode = PayloadMode::Byte0x55), Box::new(|c, p| c.bit = 2083.333 * (1.0 + p / 100.0))),
        ("Baud_0xAA -%", 0.0, 5.0, 9, false, Some((0.87, false)), Box::new(|c| c.payload_mode = PayloadMode::Byte0xAA), Box::new(|c, p| c.bit = 2083.333 * (1.0 - p / 100.0))),
        ("Baud_0xAA +%", 0.0, 5.0, 9, false, Some((0.87, false)), Box::new(|c| c.payload_mode = PayloadMode::Byte0xAA), Box::new(|c, p| c.bit = 2083.333 * (1.0 + p / 100.0))),
    ];
    let vals: Vec<Option<f64>> = std::thread::scope(|s| {
        let handles: Vec<_> = specs.iter().map(|spec| {
            s.spawn(move || {
                if quick && spec.5.is_none() {
                    return None;
                }
                let mut ch = base.clone();
                (spec.6)(&mut ch);
                Some(bin_search(&ch, spec.1, spec.2, spec.3, spec.4, &*spec.7, fw))
            })
        }).collect();
        handles.into_iter().map(|h| h.join().unwrap()).collect()
    });
    if quick {
        println!(
            "  I_sig_min floors: dark={:.2} room={:.2} low={:.2} high2.475V={:.2} flk={:.2} day160={:.2} | Jit={:.1}cyc | Width=[{:.0}..{:.0}] sat500={:.0} | Baud 0x55=[-{:.2}%,+{:.2}%] 0xAA=[-{:.2}%,+{:.2}%]",
            vals[0].unwrap(), vals[1].unwrap(), vals[2].unwrap(), vals[3].unwrap(), vals[6].unwrap(), vals[7].unwrap(),
            vals[17].unwrap(), vals[18].unwrap(), vals[19].unwrap(), vals[20].unwrap(),
            vals[21].unwrap(), vals[22].unwrap(), vals[23].unwrap(), vals[24].unwrap(),
        );
    } else {
        println!(
            "  I_sig_min: dark={:.2} room={:.2} low={:.2} high2.475V={:.2} slow={:.2} highC={:.2} flk={:.2} day160={:.2}",
            vals[0].unwrap(), vals[1].unwrap(), vals[2].unwrap(), vals[3].unwrap(),
            vals[4].unwrap(), vals[5].unwrap(), vals[6].unwrap(), vals[7].unwrap()
        );
        println!(
            "  I_amb_max: @60={:.1} @200={:.1} | V_noise: @10={:.1}mV @28.5={:.1}mV | PWM: 1k25={:.2} 1k80={:.2} 10k={:.2} | C_max: lin={:.1} nmos={:.1}",
            vals[8].unwrap(), vals[9].unwrap(), vals[10].unwrap(), vals[11].unwrap(),
            vals[12].unwrap(), vals[13].unwrap(), vals[14].unwrap(), vals[15].unwrap(), vals[16].unwrap()
        );
        println!(
            "  Jit={:.1}cyc | Width=[{:.0}..{:.0}] sat500={:.0} | Baud 0x55=[-{:.2}%,+{:.2}%] 0xAA=[-{:.2}%,+{:.2}%]",
            vals[17].unwrap(), vals[18].unwrap(), vals[19].unwrap(), vals[20].unwrap(),
            vals[21].unwrap(), vals[22].unwrap(), vals[23].unwrap(), vals[24].unwrap()
        );
    }
    let mut fails = 0;
    for (spec, v_opt) in specs.iter().zip(&vals) {
        if let Some(&v) = v_opt.as_ref() {
            let key: String = spec.0.replace("-%", "minus").replace("+%", "plus")
                .chars().map(|ch| if ch.is_ascii_alphanumeric() { ch } else { '_' }).collect();
            match spec.5 {
                Some((gate, up)) => println!("REPORT floor.{key}={v:.3} gate{}{gate}", if up { "<=" } else { ">=" }),
                None => println!("REPORT floor.{key}={v:.3}"),
            }
        }
        if let (Some((gate, is_upper)), Some(&v)) = (spec.5, v_opt.as_ref()) {
            let ok = if is_upper { v <= gate } else { v >= gate };
            if !ok {
                println!("  PHYSICS FLOOR FAIL: {} (got {v:.2}, floor {} {gate:.2})", spec.0, if is_upper { "<=" } else { ">=" });
                fails += 1;
            }
        }
    }
    fails
}

/* =========================================================================
 * Suite 4: Tier 1 Core Fleet Contract (0-Fail) + Tier 2 Borderline Telemetry
 * ========================================================================= */

pub fn run_core_fleet_contract(
    base: &SiliconChannel,
    fw: FwConsts,
    fixtures_dir: &Path,
    quick: bool,
) -> (usize, usize, usize) {
    const PAYLOAD: usize = 136;
    let mut t1_jobs = Vec::with_capacity(400);

    // 1. Core silicon corners + ambient shifts (ALWAYS runs in CI & full — hard Tier 1 contract!).
    // Pad spread: C=10..50 pF, V_trip=0.825..2.475 V (ESP32-S3 datasheet), R_pd=25..90 kOhm
    // (conservative inferred engineering spread around ESP32-S3's 45 kOhm typical; no min/max in datasheet).
    for (c, &cap) in [10.0, 19.0, 50.0].iter().enumerate() {
        for (r, &res) in [25.0, 45.0, 90.0].iter().enumerate() {
            for (t, &trip) in [0.825, 1.55, 2.475].iter().enumerate() {
                for &sig in &[10.0, 28.5, 500.0] {
                    let env = (c + r + t) % 4;
                    let mut ch = base.clone();
                    ch.pad.capacitance_pf = cap; ch.pad.r_pd_kohm = res; ch.pad.trip_v = trip;
                    ch.signal = sig; ch.ambient = [0.1, 1.5, 15.0, 20.0][env];
                    ch.bit = if ((c ^ r ^ env) & 1) != 0 { BIT_HI } else { BIT_LO };
                    ch.width = if ((t ^ env) & 1) != 0 { 390.0 } else { 340.0 };
                    ch.pad.nmos_pulldown = ((c + r + t) & 1) == 0;
                    ch.hand_ramp = true; ch.startup_probe = true;
                    ch.wrap_ccount = (t1_jobs.len() & 4) != 0;
                    ch.poll_noise_rms = 0.001;
                    ch.seed = 0x9e37_79b9u32.wrapping_add(t1_jobs.len() as u32 * 17);
                    if sig >= 160.0 { ch.tail1 = 0.17; ch.tau1 = 300.0; }
                    let mut j = SweepJob::new(
                        format!("corner C={cap:.0} R={res:.0} trip={trip:.3} amb={:.1} sig={sig:.1}", ch.ambient),
                        ch.clone(), PAYLOAD,
                    );
                    j.check_cliff = true;
                    t1_jobs.push(j);
                    let (sh, sh_cyc) = [(0.15, 120_000.0), (-0.15, 120_000.0), (0.25, 3_000_000.0), (-0.25, 3_000_000.0)][(c + r + t) % 4];
                    let mut shifted = ch;
                    shifted.shift = sh; shifted.shift_cycles = sh_cyc; shifted.seed ^= 0x5a5a;
                    let mut sj = SweepJob::new(
                        format!("shift C={cap:.0} R={res:.0} trip={trip:.3} amb={:.1}{:+.0}% sig={sig:.1}", shifted.ambient, sh * 100.0),
                        shifted, PAYLOAD,
                    );
                    sj.check_cliff = true;
                    t1_jobs.push(sj);
                }
            }
        }
    }

    // Debugging aid: IR_PROBE=ambient,signal[,seeds[,flicker_pp_ua[,floor]]] adds
    // cases at that light, the flicker at 120 Hz (run it alone with IR_ONLY=probe,
    // dump it with IR_DUMP). floor=1 runs the floor search's own cases instead
    // (passes_4phase(): its seeds, 48 bytes, the base channel's bit and noise).
    if let Some(v) = std::env::var("IR_PROBE").ok() {
        let p: Vec<f64> = v.split(',').filter_map(|x| x.parse().ok()).collect();
        let seeds = p.get(2).map_or(1, |&n| n as u32);
        let as_floor = p.get(4).is_some_and(|&f| f != 0.0);
        for k in 0..if p.len() >= 2 { seeds } else { 0 } {
            let mut d = base.clone();
            d.ambient = p[0]; d.signal = p[1];
            if let Some(&f) = p.get(3) { d.flicker_pp_ua = f; }
            if as_floor {
                d.seed = 0x7711_2233u32.wrapping_add(k * 997);
                t1_jobs.push(SweepJob::new(format!("probe amb={} sig={} floor seed={k}", p[0], p[1]), d, 48));
                continue;
            }
            d.poll_noise_rms = 0.002;
            if p[1] >= 160.0 { d.tail1 = 0.17; d.tau1 = 300.0; }
            d.bit = if k & 1 == 0 { BIT_LO } else { BIT_HI };
            d.seed = 0x7f00 + k * 13;
            t1_jobs.push(SweepJob::new(format!("probe amb={} sig={} seed={k}", p[0], p[1]), d, PAYLOAD));
        }
    }
    // Daylight at the gate (160 uA): the weakest signal it promises, a moderate one
    // and a close one, both bit-rate limits.
    for (i, &sig) in [30.0, 80.0, 500.0].iter().enumerate() {
        for (b, &bit) in [BIT_LO, BIT_HI].iter().enumerate() {
            let mut d = base.clone();
            d.ambient = 160.0; d.signal = sig; d.bit = bit; d.poll_noise_rms = 0.002;
            if sig >= 160.0 { d.tail1 = 0.17; d.tau1 = 300.0; }
            d.seed = 0x7d00 + i as u32 * 7 + b as u32;
            t1_jobs.push(SweepJob::new(format!("daylight amb=160 sig={sig:.0} bit={bit:.0}"), d, PAYLOAD));
        }
    }
    // Daylight at the pad's corners: trip at V_IL and V_IH, 9 and 30 pF. A trip
    // corner's floor scales from the daylight gate as its room floor does from
    // 4 uA (docs/infrared-requirements.md): 30 x 4.5/4 and 30 x 6/4.
    for (i, (name, pad)) in daylight_pad_corners().into_iter().enumerate() {
        let floor = match name { "trip0.825" => 34.0, "trip2.475" => 45.0, _ => 30.0 };
        for (k, &sig) in [floor, 500.0].iter().enumerate() {
            let mut d = base.clone();
            d.pad = PadParams { contact_ohm: d.pad.contact_ohm, ..pad };
            d.ambient = 160.0; d.signal = sig; d.bit = if (i + k) & 1 == 0 { BIT_LO } else { BIT_HI };
            d.poll_noise_rms = 0.002;
            if sig >= 160.0 { d.tail1 = 0.17; d.tau1 = 300.0; }
            d.seed = 0x7e00 + i as u32 * 11 + k as u32;
            t1_jobs.push(SweepJob::new(format!("daylight amb=160 sig={sig:.0} {name}"), d, PAYLOAD));
        }
    }

    // 2. Strong flash + recovery tail sweep (enclosure anchor for recovery_depth_max).
    for (si, &sig) in [160.0, 500.0, 2000.0, 10_000.0].iter().enumerate() {
        for (ti, &t1) in [0.08, 0.17, 0.34].iter().enumerate() {
            for (li, &tau) in [200.0, 300.0, 450.0].iter().enumerate() {
                let mut st = base.clone();
                st.ambient = [0.1, 1.5, 20.0][(si + ti + li) % 3];
                st.signal = sig; st.tail1 = t1; st.tau1 = tau;
                st.bit = if ((si + li) & 1) != 0 { BIT_HI } else { BIT_LO };
                st.width = if ((ti + li) & 1) != 0 { 390.0 } else { 350.0 };
                st.seed = 0x7f4a_7c15u32.wrapping_add(t1_jobs.len() as u32 * 19);
                let mut j = SweepJob::new(format!("strong sig={sig:.0} t1={t1:.2} tau={tau:.0}"), st, PAYLOAD);
                j.check_cliff = true;
                j.record_enclosure = si == 1 && ti == 1 && li == 1;
                t1_jobs.push(j);
            }
        }
    }

    // 3. PWM + ripple (incl. 95 mV PWM backlight rail enclosure anchor).
    for (fi, &hz) in [200.0, 1000.0, 4000.0, 10_000.0, 20_000.0].iter().enumerate() {
        for (ai, &amp) in [1.0, 4.0].iter().enumerate() {
            let mut lit = base.clone();
            lit.signal = if ai == 0 { 10.0 } else { 28.5 };
            lit.pwm_hz = hz; lit.pwm_ua = amp;
            lit.pwm_duty = [0.10, 0.25, 0.50, 0.80, 0.90][(fi + ai) % 5];
            lit.bit = if (fi & 1) != 0 { 2117.0 } else { 2050.0 };
            lit.seed = 0xa54f_f53au32.wrapping_add(t1_jobs.len() as u32 * 29);
            t1_jobs.push(SweepJob::new(format!("pwm {hz:.0}Hz {amp:.0}uA d={:.0}%", lit.pwm_duty * 100.0), lit, PAYLOAD));
        }
    }
    for t in 0..2u32 {
        let mut pr = base.clone();
        pr.ambient = 24.0; pr.signal = 120.0; pr.ripple_v = 0.095; pr.poll_noise_rms = 0.002;
        pr.seed = 0x42_4200 + t * 53;
        let mut j = SweepJob::new(format!("pwm-rail-95mV t={t}"), pr, PAYLOAD);
        j.record_enclosure = true;
        t1_jobs.push(j);
    }

    // The strongest signal IrDA allows (500 mW/cm^2: 30 mA), with the measured tail.
    for (i, &amb) in [0.1, 20.0].iter().enumerate() {
        let mut st = base.clone();
        st.ambient = amb; st.signal = 30_000.0; st.tail1 = 0.17; st.tau1 = 300.0;
        st.bit = if i == 0 { BIT_LO } else { BIT_HI };
        st.seed = 0x7f5a_0000 + i as u32 * 71;
        let mut j = SweepJob::new(format!("strong sig=30000 amb={amb:.1}"), st, PAYLOAD);
        j.check_cliff = true;
        t1_jobs.push(j);
    }
    // Fluorescent at IrDA A.1's level, x10; incandescent at 1000 lux with mains
    // modulation, and a deeply dimmed lamp (docs/infrared-requirements.md).
    for &hz in &[20_000.0, 100_000.0, 200_000.0] {
        let mut s = base.clone();
        s.cfl_hz = hz; s.cfl_pp_ua = 0.2; s.signal = 10.0; s.poll_noise_rms = 0.002; s.seed = 0x9c00 + (hz * 1e-3) as u32;
        t1_jobs.push(SweepJob::new(format!("fluorescent-IrDA {:.0}kHz 0.2uApp", hz * 1e-3), s, PAYLOAD));
    }
    for &(amb, pp, hz) in &[(60.0, 9.0, 120.0), (60.0, 9.0, 100.0), (20.0, 20.0, 120.0)] {
        let mut s = base.clone();
        s.ambient = amb; s.flicker_pp_ua = pp; s.flicker_hz = hz; s.signal = 28.5; s.poll_noise_rms = 0.002;
        s.seed = 0x9d00 + amb as u32 + hz as u32;
        t1_jobs.push(SweepJob::new(format!("incandescent {amb:.0}uA {pp:.0}pp {hz:.0}Hz"), s, PAYLOAD));
    }

    // A large ambient change between calibration and the packet, as fast as the
    // requirements allow: a Stick calibrated indoors carried into sunlight, or
    // the reverse, receiving at the floor of where it ends up.
    for (i, &(sa, a, sig)) in [(1.5, 160.0, 30.0), (160.0, 1.5, 4.0), (0.1, 60.0, 4.0), (60.0, 0.1, 4.0), (20.0, 160.0, 30.0)].iter().enumerate() {
        let mut s = base.clone();
        s.use_startup_ambient = true; s.startup_ambient = sa; s.ambient = a;
        s.ramp_cycles = slow_ramp_cycles(sa, a);
        s.ambient_grace_ms = s.ramp_cycles / 240_000.0 + 20.0;
        s.signal = sig; s.poll_noise_rms = 0.002; s.bit = if i & 1 == 0 { BIT_LO } else { BIT_HI };
        s.seed = 0x9e00 + i as u32 * 29;
        t1_jobs.push(SweepJob::new(format!("slow-change {sa:.1}->{a:.0}uA sig={sig:.0}"), s, PAYLOAD));
    }
    // A peer coming closer through the signal floor: the packet begins under it
    // and brightens byte by byte. Bytes at 4 uA and above must decode.
    for (i, &(amb, from, to)) in [(0.1, 0.8, 12.0), (1.5, 0.8, 12.0), (20.0, 1.0, 8.0), (160.0, 10.0, 60.0)].iter().enumerate() {
        let floor: f64 = if amb > 20.0 { 30.0 } else { 4.0 };
        let mut s = base.clone();
        s.ambient = amb; s.signal = to; s.approach_from_ua = from; s.poll_noise_rms = 0.002;
        s.required_from_byte = (((floor - from) / (to - from)) * (PAYLOAD - 1) as f64).ceil() as usize;
        s.bit = if i & 1 == 0 { BIT_HI } else { BIT_LO };
        s.seed = 0x9f00 + i as u32 * 31;
        t1_jobs.push(SweepJob::new(format!("approach amb={amb:.1} {from:.1}->{to:.0}uA"), s, PAYLOAD));
    }

    // 4. In-envelope structural contract scenarios (rearm, lull, teleport, mid-step, W1, W3, W4,
    //    beyond-cliff sun quiet, AR1, CFL, moderate 50 uA remote/FaceID, highTrip, substitute PINs).
    for samp in 0..3i32 {
        for &sig in &[6.0, 28.5, 500.0] {
            let mut c = base.clone();
            c.immediate_rearm_sample = samp; c.signal = sig;
            if sig >= 160.0 { c.tail1 = 0.17; c.tau1 = 300.0; }
            c.seed = 0x8200 + samp as u32 * 31 + sig as u32;
            t1_jobs.push(SweepJob::new(format!("immediate-rearm s={samp} sig={sig:.0}"), c, 16));
        }
    }
    for t in 0..2u32 {
        let mut lull = base.clone();
        lull.signal = 12.0; lull.poll_noise_rms = 0.003; lull.pfm_spike_v = 0.035; lull.lull_ms = 50.0;
        lull.seed = 0x8400 + t * 59;
        t1_jobs.push(SweepJob::new(format!("nonstationary-lull-50ms t={t}"), lull, PAYLOAD));
    }
    for (i, &(sa, a, sig)) in [(0.1, 50.0, 2000.0), (0.1, 150.0, 3000.0), (150.0, 0.1, 1800.0)].iter().enumerate() {
        let mut tp = base.clone();
        tp.use_startup_ambient = true; tp.startup_ambient = sa; tp.ambient = a; tp.ambient_grace_ms = 0.0;
        tp.signal = sig; tp.tail1 = 0.17; tp.tau1 = 300.0; tp.payload_mode = PayloadMode::Byte0xAA;
        tp.min_recovery_rx = 32; tp.poll_noise_rms = 0.002; tp.pfm_spike_v = 0.025; tp.seed = 0x2300 + i as u32 * 137;
        t1_jobs.push(SweepJob::new(format!("teleport-0ms {sa:.1}->{a:.1}uA"), tp, 48));
    }
    for (i, &(sa, a, sig)) in [(1.5, 15.0, 60.0), (1.5, 40.0, 120.0), (40.0, 1.5, 60.0)].iter().enumerate() {
        for mode in [PayloadMode::Byte0xAA, PayloadMode::Byte0x55] {
            let mut s = base.clone();
            s.use_startup_ambient = true; s.mid_packet_step = true; s.startup_ambient = sa; s.ambient = a;
            s.signal = sig; s.payload_mode = mode; s.min_recovery_rx = 48; s.poll_noise_rms = 0.0015;
            s.seed = 0x9300 + i as u32 * 40 + mode as u32 * 13;
            t1_jobs.push(SweepJob::new(format!("mid-step {sa:.1}->{a:.1}uA {mode:?}"), s, 64));
        }
    }
    for (i, &(amb, sig, qonly)) in [(0.1, 6.0, false), (1.5, 6.0, false), (15.0, 10.0, false), (25.0, 0.0, true)].iter().enumerate() {
        let mut s = base.clone();
        s.no_cal_stalls = true; s.ambient = amb; s.signal = sig; s.check_no_false_only = qonly;
        s.poll_noise_rms = 0.0015; s.seed = 0x9100 + i as u32 * 50;
        t1_jobs.push(SweepJob::new(format!("W1 quiet-cal->bursty amb={amb:.1} sig={sig:.1}"), s, PAYLOAD));
    }
    for &(cap, trip, nmos) in &[(45.0, 1.10, true), (55.0, 0.95, false), (60.0, 0.95, true)] {
        let mut s = base.clone();
        s.pad.capacitance_pf = cap; s.pad.r_pd_kohm = 80.0; s.pad.trip_v = trip; s.pad.nmos_pulldown = nmos;
        s.signal = 28.5; s.payload_mode = PayloadMode::All256; s.poll_noise_rms = 0.0015;
        s.seed = 0x9400 + cap as u32 * 37;
        let mut j = SweepJob::new(format!("W3 all-256B C={cap:.0} trip={trip:.2} nmos={nmos}"), s, 256);
        j.check_cliff = true;
        t1_jobs.push(j);
    }
    for (i, &sig) in [12.0, 500.0].iter().enumerate() {
        let mut s = base.clone();
        s.signal = sig; s.tail1 = 0.17; s.tau1 = 300.0; s.tail2 = 0.04; s.tau2 = 7200.0;
        s.self_tx_ua = 12_000.0; s.self_tx_gap_us = 140.0; s.post_tx_pfm_v = 0.020;
        s.post_tx_droop_v = 0.060; s.post_tx_droop_us = 500.0; s.poll_noise_rms = 0.002;
        s.seed = 0x9500 + i as u32 * 43;
        t1_jobs.push(SweepJob::new(format!("W4 12mA+30us-tail+-60mV-droop sig={sig:.0}"), s, 48));
    }
    for &(amb, sig) in &[(500.0, 60.0), (1500.0, 60.0), (500.0, 0.5)] {
        let mut s = base.clone();
        s.ambient = amb; s.signal = sig; s.check_no_false_only = true;
        s.poll_noise_rms = 0.003; s.pfm_spike_v = 0.035; s.seed = 0x3600 + amb as u32;
        t1_jobs.push(SweepJob::new(format!("beyond-cliff-sun amb={amb:.0} sig={sig:.1}"), s, PAYLOAD));
    }
    for &(rho, sig) in &[(0.70, 8.0), (0.85, 28.5)] {
        let mut s = base.clone();
        s.poll_noise_rms = 0.003; s.poll_noise_rho = rho; s.pfm_spike_v = 0.020; s.signal = sig;
        s.seed = 0x9700 + (rho * 100.0) as u32;
        t1_jobs.push(SweepJob::new(format!("AR1-noise rho={rho:.2} sig={sig:.1}"), s, PAYLOAD));
    }
    for &(hz, pp, sig) in &[(50_000.0, 4.0, 22.0), (80_000.0, 6.0, 28.5), (100_000.0, 8.0, 28.5)] {
        let mut s = base.clone();
        s.cfl_hz = hz; s.cfl_pp_ua = pp; s.signal = sig; s.poll_noise_rms = 0.002; s.seed = 0x9800 + (hz * 1e-3) as u32;
        t1_jobs.push(SweepJob::new(format!("CFL {:.0}kHz {pp:.0}uApp", hz * 1e-3), s, PAYLOAD));
    }
    {
        // Remote controls (docs/infrared-requirements.md): carriers of 36-56 kHz [Vishay
        // 80071], from across a room to a TSAL6200 at 1 A pressed at 5 cm (600 mW/sr:
        // ~1.7 mA on a BPV10NF 20% above typical). The bytes a burst makes are
        // telemetry (see in_requirements); a packet after it must decode.
        for &amp in &[4.0, 40.0, 400.0, 1700.0] {
            let kinds: [(&str, HoldoutInterferer); 3] = [
                ("RC5-36kHz", HoldoutInterferer::RemoteRc5 { amp_ua: amp, burst_start: 0.0 }),
                ("SIRC-40kHz", HoldoutInterferer::RemoteSonySirc { amp_ua: amp, burst_start: 0.0 }),
                ("56kHz", HoldoutInterferer::Remote56k25 { amp_ua: amp, burst_start: 0.0 }),
            ];
            for (i, (name, h)) in kinds.into_iter().enumerate() {
                let mut r = base.clone();
                r.holdout = h; r.signal = 0.0; r.check_no_false_only = true; r.poll_noise_rms = 0.002;
                r.seed = 0x9e00 + amp as u32 + 7 * i as u32;
                t1_jobs.push(SweepJob::new(format!("remote {name} {amp:.0}uA quiet"), r.clone(), 48));
                r.signal = 10.0; r.check_no_false_only = false; r.seed += 0x100;
                t1_jobs.push(SweepJob::new(format!("remote {name} {amp:.0}uA -> RX"), r, 48));
            }
            let mut n = base.clone();
            n.tv_remote_ua = amp; n.signal = 0.0; n.check_no_false_only = true; n.poll_noise_rms = 0.002;
            n.seed = 0x9f00 + amp as u32;
            t1_jobs.push(SweepJob::new(format!("remote NEC-38kHz {amp:.0}uA quiet"), n.clone(), 48));
            n.signal = 10.0; n.check_no_false_only = false; n.seed += 0x100;
            t1_jobs.push(SweepJob::new(format!("remote NEC-38kHz {amp:.0}uA -> RX"), n, 48));
        }
        let mut tv = base.clone();
        tv.tv_remote_ua = 50.0; tv.signal = 28.5; tv.poll_noise_rms = 0.002; tv.seed = 0x9932;
        t1_jobs.push(SweepJob::new("NEC-38kHz 50uA -> RX", tv, 48));
        for &amp in &[50.0, 300.0] {
            let mut fq = base.clone();
            fq.faceid_ua = amp; fq.signal = 0.0; fq.check_no_false_only = true; fq.seed = 0x9a00 + amp as u32;
            t1_jobs.push(SweepJob::new(format!("FaceID-quiet {amp:.0}uA"), fq, 48));
        }
        let mut fr = base.clone();
        fr.faceid_ua = 50.0; fr.signal = 28.5; fr.seed = 0x9ab2;
        t1_jobs.push(SweepJob::new("FaceID-RX 50uA", fr, 48));
    }
    for &(trip, hyst, vdd, sig) in &[(2.475, 0.10, 3.30, 15.0), (2.325, 0.08, 3.10, 28.5)] {
        let mut s = base.clone();
        s.pad.trip_v = trip; s.pad.hyst_v = hyst; s.pad.vdd_v = vdd; s.signal = sig;
        s.poll_noise_rms = 0.0025; s.pfm_spike_v = 0.020; s.seed = 0x9600 + (trip * 100.0) as u32;
        t1_jobs.push(SweepJob::new(format!("highTrip {trip:.3}V vdd={vdd:.2}V"), s, PAYLOAD));
    }
    for &(cap, edge, sig, name) in &[(75.0, 0.0, 28.5, "BPW34FA-75pF"), (19.0, 24.0, 28.5, "VBP104FAS-100ns")] {
        let mut s = base.clone();
        s.pad.capacitance_pf = cap; s.pulse_edge_cycles = edge; s.signal = sig; s.poll_noise_rms = 0.002;
        s.seed = 0x9b00 + cap as u32;
        t1_jobs.push(SweepJob::new(format!("sub-{name}"), s, PAYLOAD));
    }
    let mut enc_day = base.clone();
    enc_day.ambient = 20.0; enc_day.signal = 60.0; enc_day.poll_noise_rms = 0.002; enc_day.pfm_spike_v = 0.020;
    enc_day.seed = 0x1000;
    let mut ej = SweepJob::new("daylight-enclosure", enc_day, PAYLOAD);
    ej.record_enclosure = true;
    t1_jobs.push(ej);

    // Tier 2 Telemetry: borderline cliff-edge weak3.5/4.0 sweeps (also feeds weak_dip_min
    // enclosure anchor) + extreme 300 uA NEC/FaceID interference.
    let mut t2_jobs = Vec::with_capacity(70);
    for phase in 0..(if quick { 16 } else { 64 }) {
        let mut w = base.clone();
        w.ambient = if (phase & 1) != 0 { 1.5 } else { 0.1 };
        w.signal = if (phase & 1) != 0 { 3.5 } else { 4.0 };
        w.bit = [2056.0, 2071.0, 2083.0, 2110.0][(phase / 2) % 4];
        w.width = if (phase & 1) != 0 { 390.0 } else { 350.0 };
        w.seed = 0x91e1_0da5u32.wrapping_add(phase as u32 * 37);
        let mut j = SweepJob::new(format!("weak{:.1} ph={phase} amb={:.1}", w.signal, w.ambient), w, PAYLOAD);
        j.record_enclosure = phase < 16;
        t2_jobs.push(j);
    }
    {
        let mut tv = base.clone();
        tv.tv_remote_ua = 300.0; tv.signal = 28.5; tv.poll_noise_rms = 0.002; tv.seed = 0x9a2c;
        t2_jobs.push(SweepJob::new("NEC-38kHz 300uA -> RX", tv, 48));
        let mut fr = base.clone();
        fr.faceid_ua = 300.0; fr.signal = 28.5; fr.seed = 0x9bac;
        t2_jobs.push(SweepJob::new("FaceID-RX 300uA", fr, 48));
    }

    // Cases outside docs/infrared-requirements.md run as telemetry.
    let (gated, outside): (Vec<SweepJob>, Vec<SweepJob>) = t1_jobs.into_iter().partition(|j| in_requirements(&j.ch));
    let mut t1_jobs = gated;
    t2_jobs.extend(outside);
    let enclosure = Mutex::new(EnclosureStats::new());
    run_pool(&mut t1_jobs, fw, Some(&enclosure));
    run_pool(&mut t2_jobs, fw, Some(&enclosure));

    let (mut t1_fail, mut undecodable) = (0usize, 0usize);
    for j in &t1_jobs {
        if j.cliff_kind != 0 { undecodable += 1; }
        if j.err != 0 {
            if t1_fail < 30 {
                println!("  TIER1 FAIL {} (cliff={} reconf={} silent={}) err={}", j.label, j.cliff_kind, j.reconfigures, j.wrong_silent, j.err);
            }
            t1_fail += 1;
        }
    }
    println!("REPORT fleet.gated_cases={}", t1_jobs.len());
    println!("REPORT fleet.gated_fails={t1_fail}");
    let mut t2_fail = 0usize;
    for j in &t2_jobs {
        if j.err != 0 {
            if t2_fail < 12 {
                println!("  TELEMETRY {} (cliff={} reconf={} silent={}) err={}", j.label, j.cliff_kind, j.reconfigures, j.wrong_silent, j.err);
            }
            t2_fail += 1;
        }
    }
    println!("REPORT fleet.telemetry_cases={}", t2_jobs.len());
    println!("REPORT fleet.telemetry_fails={t2_fail}");
    println!(
        "=== 4. Core Fleet Contract (Tier 1: {} cases, {undecodable} cliff-checked quiet): {t1_fail} failed | Borderline Telemetry (Tier 2: {} cases): {t2_fail} failed ===",
        t1_jobs.len(), t2_jobs.len()
    );
    (
        t1_fail,
        check_hardware_enclosure(fixtures_dir, &enclosure.into_inner().unwrap()),
        t2_fail,
    )
}

/* =========================================================================
 * Suite 5: Widened Dual Evolutionary Falsifier (0.825..2.475 V, 5%..95% PWM)
 * ========================================================================= */

#[allow(clippy::too_many_arguments)]
pub fn run_falsifier_mode(
    mode_name: &str, base: &SiliconChannel, weak_mode: bool,
    mu: usize, lambda: usize, gens: usize, mut fseed: u32, fw: FwConsts,
) -> (usize, usize, usize, usize) {
    #[derive(Clone)]
    struct Cand { g: [f64; 16], score: f64 }
    let mut pop: Vec<Cand> = (0..mu + lambda).map(|_| Cand { g: [0.0; 16], score: -1.0 }).collect();
    for c in &mut pop[..mu] { for x in &mut c.g { *x = frand_u(&mut fseed); } }
    let (mut evals, mut hits, mut cliffs, mut cliff_false) = (0, 0, 0, 0);

    for gen in 0..gens {
        let (start_idx, total) = if gen == 0 { (0, mu) } else { (mu, mu + lambda) };
        let sigma = 0.28 * (1.0 - 0.65 * (gen as f64 / gens as f64));
        let mut gen_jobs = Vec::with_capacity(total - start_idx);
        for bi in 0..(total - start_idx) {
            let i = start_idx + bi;
            if gen > 0 {
                let parent = pop[i % mu].g;
                for (j, &p) in parent.iter().enumerate() {
                    pop[i].g[j] = (p + (frand_u(&mut fseed) - frand_u(&mut fseed)) * sigma).clamp(0.0, 1.0);
                }
            }
            let g = pop[i].g;
            let ev_id = (evals + bi) as u32;
            let mut ev = base.clone();
            ev.pad.nmos_pulldown = (ev_id & 1) != 0;
            ev.pad.trip_v = 0.825 + g[2] * 1.650; // Full ESP32-S3 0.825..2.475 V
            ev.use_startup_ambient = true;
            ev.bit = 2050.0 + g[7] * 67.0;
            ev.edge_jitter_cycles = 24.0 + g[12] * 36.0;
            ev.payload_mode = match ((g[14] * 4.0) as u32) % 4 {
                1 => PayloadMode::Byte0x55, 2 => PayloadMode::Byte0xAA, 3 => PayloadMode::Alt, _ => PayloadMode::Prng,
            };
            if weak_mode {
                ev.pad.capacitance_pf = 10.0 + g[0] * 45.0;
                ev.pad.r_pd_kohm = 28.0 + g[1] * 57.0;
                ev.startup_ambient = 0.1 * 200.0_f64.powf(g[3]);
                ev.ambient = 0.1 * 200.0_f64.powf(g[4]);
                ev.ambient_grace_ms = 0.25 + g[13] * 5.75;
                ev.signal = 3.5 * 7.2_f64.powf(g[5]);
                ev.width = 338.0 + g[6] * 260.0;
                ev.poll_noise_rms = g[8] * 0.0025;
                ev.pfm_spike_v = g[9] * 0.025;
                ev.post_tx_pfm_v = g[11] * 0.015;
                ev.pad.contact_ohm = g[10] * 300.0;
                ev.inter_byte_gap_us = if g[15] < 0.5 { 0.0 } else { (g[15] - 0.5) * 160.0 };
            } else {
                ev.pad.capacitance_pf = 10.0 + g[0] * 70.0;
                ev.pad.r_pd_kohm = 25.0 + g[1] * 65.0;
                ev.startup_ambient = 0.1 * 1500.0_f64.powf(g[3]);
                ev.ambient = 0.1 * 1500.0_f64.powf(g[4]);
                ev.ambient_grace_ms = 0.25 + g[13] * 7.75;
                ev.signal = 6.0 * 500.0_f64.powf(g[5]);
                ev.width = 300.0 + g[6] * 540.0;
                ev.poll_noise_rms = g[8] * 0.004;
                ev.pfm_spike_v = g[9] * 0.040;
                ev.post_tx_pfm_v = g[11] * 0.025;
                ev.pad.contact_ohm = g[10] * 450.0;
                if g[15] > 0.65 {
                    ev.pwm_hz = 200.0 * 280.0_f64.powf((g[15] - 0.65) / 0.35);
                    ev.pwm_ua = 1.0 + g[13] * 4.0;
                    ev.pwm_duty = 0.05 + g[14] * 0.90;
                } else if g[15] > 0.35 {
                    ev.flicker_hz = if (ev_id & 2) != 0 { 100.0 } else { 120.0 };
                    ev.flicker_pp_ua = (ev.ambient * 0.9).min(30.0);
                }
                if ev.signal >= 60.0 { ev.tail1 = 0.17; ev.tau1 = 300.0; }
                if ev.signal >= 1000.0 { ev.tail2 = g[12] * 0.05; ev.tau2 = 1800.0; }
                if (ev_id & 3) == 0 {
                    ev.self_tx_ua = 3000.0; ev.self_tx_gap_us = 140.0 + g[12] * 120.0;
                    ev.tail1 = 0.17; ev.tau1 = 300.0;
                    if ev.tail2 == 0.0 { ev.tail2 = 0.04; ev.tau2 = 1800.0; }
                }
            }
            ev.seed = (if weak_mode { 0x9_0000 } else { 0x5_0000 }) + ev_id * 263;
            let mut j = SweepJob::new("", ev, 48);
            j.check_cliff = true;
            gen_jobs.push(j);
        }
        run_pool(&mut gen_jobs, fw, None);
        for (bi, j) in gen_jobs.iter().enumerate() {
            let i = start_idx + bi;
            cliffs += usize::from(j.cliff_kind != 0);
            evals += 1;
            // Black-box channel difficulty tie-breaker (zero dependence on decoder internals).
            let hardness = if j.cliff_kind != 0 {
                0.0
            } else {
                let ev = &j.ch;
                (ev.ambient + ev.pwm_ua + 1.0) / ev.signal.max(0.1)
                    + ev.poll_noise_rms * 200.0
                    + ev.pfm_spike_v * 50.0
            };
            pop[i].score = f64::from(j.err) * 100_000.0 + hardness;
            if j.err != 0 {
                hits += 1;
                if j.cliff_kind != 0 { cliff_false += 1; }
                if hits <= 12 {
                    let ev = &j.ch;
                    println!(
                        "  FALSIFIED[{mode_name}] eval {evals} (cliff={} reconf={} mode={:?}): C={:.1} R={:.1} trip={:.3} amb={:.1}->{:.1}(g={:.1}ms) sig={:.1} w={:.0} nv={:.2}mV pfm={:.0}mV pwm={:.1}uA@{:.0}Hz/{:.0}% err={}",
                        j.cliff_kind, j.reconfigures, ev.payload_mode,
                        ev.pad.capacitance_pf, ev.pad.r_pd_kohm, ev.pad.trip_v,
                        ev.startup_ambient, ev.ambient, ev.ambient_grace_ms, ev.signal, ev.width,
                        ev.poll_noise_rms * 1000.0, ev.pfm_spike_v * 1000.0,
                        ev.pwm_ua, ev.pwm_hz, ev.pwm_duty * 100.0, j.err
                    );
                }
            }
        }
        pop[..total].sort_by(|a, b| b.score.total_cmp(&a.score));
    }
    (hits, evals, cliffs, cliff_false)
}

/* =========================================================================
 * Suite 5b: Joint random falsifier (gating)
 * ========================================================================= */

/// The weakest signal the requirements ask for at an ambient and trip
/// (docs/infrared-requirements.md, Range): 4 uA up to room light (60 uA),
/// 30 uA at the 160 uA daylight gate and on a line between, scaled for the
/// trip corners as the page scales them (4.5 at 0.825 V, 6.0 at 2.475 V,
/// from 4 at mid-rail).
pub fn weakest_signal(ambient: f64, trip_v: f64) -> f64 {
    let room = if ambient <= 60.0 { 4.0 } else { 4.0 + 26.0 * ((ambient - 60.0) / 100.0).min(1.0) };
    let mid = 1.65;
    let corner = if trip_v < mid { 1.0 + 0.125 * (mid - trip_v) / 0.825 } else { 1.0 + 0.5 * (trip_v - mid) / 0.825 };
    room * corner
}

/// One draw from everything the requirements ask the receiver to handle, all
/// of it at once: the fleet holds one or two quantities at their limits, and
/// a defect that needs three at once is found only by drawing them together.
/// Uniform within each range (log-uniform for light), never steered by
/// failures: the rate of failures it finds is the rate in the contract.
pub fn joint_draw(base: &SiliconChannel, seed: &mut u32, id: u32) -> SiliconChannel {
    let mut u = || frand_u(seed);
    let mut c = base.clone();
    c.pad.capacitance_pf = 9.0 + u() * 21.0;
    c.pad.trip_v = 0.825 + u() * 1.65;
    c.pad.r_pd_kohm = 25.0 + u() * 65.0;
    c.pad.nmos_pulldown = u() < 0.5;
    c.bit = BIT_LO + u() * (BIT_HI - BIT_LO);
    c.width = 338.0 + u() * 197.0;
    c.edge_jitter_cycles = u() * 135.0;
    c.inter_byte_gap_us = if u() < 0.5 { 0.0 } else { u() * 160.0 };
    c.payload_mode = match (u() * 4.0) as u32 {
        1 => PayloadMode::Byte0x55, 2 => PayloadMode::Byte0xAA, 3 => PayloadMode::Alt, _ => PayloadMode::Prng,
    };
    // Light from a dark room (0.1 uA) to the daylight gate, a third of the
    // draws carried from another level at the fastest change allowed.
    let log_amb = |x: f64| 0.1 * 1600.0_f64.powf(x);
    c.ambient = log_amb(u());
    c.ambient_grace_ms = 0.25 + u() * 7.75;
    if u() < 0.33 {
        c.use_startup_ambient = true;
        c.startup_ambient = log_amb(u());
        c.ramp_cycles = slow_ramp_cycles(c.startup_ambient, c.ambient);
    }
    let brightest = if c.use_startup_ambient { c.ambient.max(c.startup_ambient) } else { c.ambient };
    // A filament lamp: 15% modulation at 60 uA, deeper at a lower mean, to
    // 100% at 20 uA, at 100 or 120 Hz; half the draws in sunlight or the dark.
    if u() < 0.5 && c.ambient <= 60.0 {
        let deepest = if c.ambient <= 20.0 { 1.0 } else { 1.0 - 0.85 * (c.ambient - 20.0) / 40.0 };
        c.flicker_hz = if u() < 0.5 { 100.0 } else { 120.0 };
        c.flicker_pp_ua = 2.0 * c.ambient * deepest * u();
    }
    // The board's noise at fleet levels. Ripple as the real quiet captures
    // show it: their strongest coherent component, 1 to 47 kHz, moves a
    // reading by 0.2-0.3% (1.1 cycles of 348 at 32 kHz, 1.3 of 567 at
    // 47 kHz after a transfer), 2-5 mV on the trip; drawn to 6 mV. The 95 mV
    // backlight-rail case stays a fleet case.
    c.poll_noise_rms = u() * 0.003;
    c.pfm_spike_v = u() * 0.035;
    c.post_tx_pfm_v = u() * 0.025;
    let floor = weakest_signal(brightest, c.pad.trip_v);
    c.signal = floor * (30_000.0 / floor).powf(u());
    c.ripple_v = u() * 0.006;
    if c.signal >= 60.0 && u() < 0.7 {
        c.tail1 = u() * 0.17;
        c.tau1 = 50.0 + u() * 250.0;
    }
    c.seed = 0x7_0000 + id * 389;
    // Attribution while debugging: IR_JOINT_ZERO=ripple,jitter,... draws the
    // same channel without those components.
    if let Ok(zero) = std::env::var("IR_JOINT_ZERO") {
        for z in zero.split(',') {
            match z {
                "ripple" => c.ripple_v = 0.0,
                "jitter" => c.edge_jitter_cycles = 0.0,
                "gap" => c.inter_byte_gap_us = 0.0,
                "noise" => c.poll_noise_rms = 0.0,
                "pfm" => { c.pfm_spike_v = 0.0; c.post_tx_pfm_v = 0.0; }
                "flicker" => { c.flicker_pp_ua = 0.0; c.flicker_hz = 0.0; }
                "ramp" => { c.use_startup_ambient = false; c.startup_ambient = c.ambient; c.ramp_cycles = 0.0; }
                "tail" => { c.tail1 = 0.0; c.tau1 = 0.0; }
                _ => {}
            }
        }
    }
    c
}

/// Draws jointly from the requirements and runs each; every error gates.
pub fn run_joint_falsifier(base: &SiliconChannel, fw: FwConsts, draws: usize, mut seed: u32) -> usize {
    let mut jobs = Vec::with_capacity(draws);
    for i in 0..draws {
        let c = joint_draw(base, &mut seed, i as u32);
        debug_assert!(in_requirements(&c));
        let label = format!(
            "joint #{i} C={:.1} R={:.0} trip={:.3} amb={:.2}{} flk={:.1}@{:.0} sig={:.1} bit={:.0} w={:.0} jit={:.0} gap={:.0} nv={:.1}mV pfm={:.0}mV rip={:.0}mV tail={:.2}/{:.0}",
            c.pad.capacitance_pf, c.pad.r_pd_kohm, c.pad.trip_v, c.ambient,
            if c.use_startup_ambient { format!("(from {:.2})", c.startup_ambient) } else { String::new() },
            c.flicker_pp_ua, c.flicker_hz, c.signal, c.bit, c.width, c.edge_jitter_cycles, c.inter_byte_gap_us,
            c.poll_noise_rms * 1e3, c.pfm_spike_v * 1e3, c.ripple_v * 1e3, c.tail1, c.tau1,
        );
        let mut j = SweepJob::new(label, c, 48);
        j.check_cliff = true;
        jobs.push(j);
    }
    let outside = jobs.iter().filter(|j| !in_requirements(&j.ch)).count();
    run_pool(&mut jobs, fw, None);
    let mut fails = 0usize;
    let mut silent = 0usize;
    for j in &jobs {
        if j.err != 0 {
            fails += 1;
            silent += usize::from(j.cliff_kind != 0 || j.wrong_silent != 0);
            if fails <= 200 {
                println!("  JOINT FAIL {} (cliff={} silent={}) err={}", j.label, j.cliff_kind, j.wrong_silent, j.err);
            }
        }
    }
    println!("REPORT joint.draws={draws}");
    println!("REPORT joint.fails={fails}");
    println!("REPORT joint.silent={silent}");
    println!(
        "=== 5b. Joint Random Falsifier ({draws} draws from the requirements{}): {fails} failed ({silent} with a wrong byte) ===",
        if outside > 0 { format!(", {outside} OUTSIDE THEM") } else { String::new() }
    );
    fails + outside
}

/* =========================================================================
 * Suite 6: Profile B — Sealed Unseen-Waveform Holdout & 10 s Quiet FAR
 * ========================================================================= */

pub fn run_profile_b_holdout(base: &SiliconChannel, fw: FwConsts) -> (usize, usize) {
    let mut jobs = Vec::new();
    for &hz in &[100.0, 120.0] {
        for &cut in &[0.25, 0.50, 0.70] {
            for &(peak, sig, qonly) in &[(20.0, 0.0, true), (50.0, 0.0, true), (20.0, 35.0, false), (40.0, 80.0, false)] {
                let mut s = base.clone();
                s.ambient = 2.0; s.signal = sig; s.check_no_false_only = qonly; s.poll_noise_rms = 0.002;
                s.holdout = HoldoutInterferer::TriacDimmer { hz, cut_frac: cut, peak_ua: peak };
                s.seed = 0xb100 + (hz as u32) * 7 + (cut * 100.0) as u32 * 3 + peak as u32;
                let mut j = SweepJob::new(
                    format!("Holdout-Triac {hz:.0}Hz cut={:.0}% pk={peak:.0}uA {}", cut * 100.0, if qonly { "quiet" } else { "RX" }),
                    s, 48,
                );
                j.check_cliff = !qonly;
                jobs.push(j);
            }
        }
    }
    for &hz in &[200.0, 240.0, 400.0, 500.0] {
        for &duty in &[0.05, 0.10, 0.90, 0.95] {
            for &(amp, sig, qonly) in &[(6.0, 0.0, true), (4.0, 28.5, false), (8.0, 60.0, false)] {
                let mut s = base.clone();
                s.pwm_hz = hz; s.pwm_duty = duty; s.pwm_ua = amp; s.signal = sig;
                s.check_no_false_only = qonly; s.poll_noise_rms = 0.002;
                s.seed = 0xb200 + (hz as u32) * 5 + (duty * 100.0) as u32 + amp as u32;
                let mut j = SweepJob::new(
                    format!("Holdout-LowPWM {hz:.0}Hz d={:.0}% {amp:.0}uA {}", duty * 100.0, if qonly { "quiet" } else { "RX" }),
                    s, 48,
                );
                j.check_cliff = !qonly;
                jobs.push(j);
            }
        }
    }
    for &amp in &[50.0, 150.0, 300.0] {
        for (ki, (kname, kind)) in [
            ("56kHz-25%", HoldoutInterferer::Remote56k25 { amp_ua: amp, burst_start: 0.0 }),
            ("36kHz-RC5", HoldoutInterferer::RemoteRc5 { amp_ua: amp, burst_start: 0.0 }),
            ("40kHz-SIRC", HoldoutInterferer::RemoteSonySirc { amp_ua: amp, burst_start: 0.0 }),
        ].into_iter().enumerate() {
            let mut s = base.clone();
            s.signal = 28.5; s.poll_noise_rms = 0.002; s.holdout = kind;
            s.seed = 0xb300 + amp as u32 + ki as u32 * 11;
            jobs.push(SweepJob::new(format!("Holdout-Remote {kname} {amp:.0}uA -> 1ms RX"), s, 48));
        }
    }
    for &sig in &[500.0, 2000.0, 5000.0] {
        for &(share, tau) in &[(0.10, 200.0), (0.16, 350.0), (0.08, 600.0)] {
            let mut s = base.clone();
            s.signal = sig; s.power_law_tail_share = share; s.power_law_tail_tau = tau;
            s.poll_noise_rms = 0.002; s.seed = 0xb400 + sig as u32 + tau as u32;
            let mut j = SweepJob::new(format!("Holdout-PowerLawTail sig={sig:.0} s={share:.2} tau={tau:.0}"), s, 64);
            j.check_cliff = true;
            jobs.push(j);
        }
    }
    for &(pfm_v, rate_hz, pink, sig, qonly) in &[
        (0.030, 8_000.0, 0.002, 0.0, true), (0.040, 25_000.0, 0.003, 0.0, true),
        (0.025, 10_000.0, 0.002, 12.0, false), (0.035, 20_000.0, 0.003, 28.5, false),
        (0.030, 15_000.0, 0.0025, 500.0, false),
    ] {
        let mut s = base.clone();
        s.signal = sig; s.check_no_false_only = qonly; s.poisson_pfm_v = pfm_v;
        s.poisson_pfm_rate_hz = rate_hz; s.pink_noise_rms = pink;
        if sig >= 160.0 { s.power_law_tail_share = 0.12; s.power_law_tail_tau = 300.0; }
        s.seed = 0xb500 + (rate_hz * 1e-2) as u32 + sig as u32;
        let mut j = SweepJob::new(
            format!("Holdout-PoissonPFM+Pink {:.0}mV@{:.0}kHz {}", pfm_v * 1000.0, rate_hz * 1e-3, if qonly { "quiet" } else { "RX" }),
            s, 64,
        );
        j.check_cliff = !qonly;
        jobs.push(j);
    }
    for t in 0..4u32 {
        let mut s = base.clone();
        s.ambient = 5.0; s.signal = if t < 2 { 45.0 } else { 600.0 };
        s.holdout = HoldoutInterferer::TriacDimmer { hz: 120.0, cut_frac: 0.45, peak_ua: 20.0 };
        s.poisson_pfm_v = 0.025; s.poisson_pfm_rate_hz = 12_000.0; s.pink_noise_rms = 0.002;
        if s.signal >= 160.0 { s.power_law_tail_share = 0.12; s.power_law_tail_tau = 280.0; }
        s.pad.trip_v = if (t & 1) != 0 { 2.35 } else { 0.90 };
        s.seed = 0xb600 + t * 53;
        let mut j = SweepJob::new(format!("Holdout-Combined trip={:.2} sig={:.0} t={t}", s.pad.trip_v, s.signal), s, 64);
        j.check_cliff = true;
        jobs.push(j);
    }

    run_pool(&mut jobs, fw, None);
    let mut fails = 0;
    for j in &jobs {
        if j.err != 0 {
            if fails < 20 { println!("  HOLDOUT FAIL {} (cliff={}) err={}", j.label, j.cliff_kind, j.err); }
            fails += 1;
        }
    }
    println!("=== 6a. Profile B Sealed Unseen-Waveform Holdout: {} cases, {fails} failed ===", jobs.len());
    (fails, jobs.len())
}

fn dump_far_record(f: &mut impl std::io::Write, o: &InfraredObservation) {
    f.write_all(&o.end_cycle.to_le_bytes()).unwrap();
    f.write_all(&o.duration.to_le_bytes()).unwrap();
    f.write_all(&[o.flags, o.sample_gap_cycles]).unwrap();
    f.write_all(&o.floating_blocks.to_le_bytes()).unwrap();
    f.write_all(&o.floating_cycles.to_le_bytes()).unwrap();
}

pub fn run_quiet_far(base: &SiliconChannel, fw: FwConsts, total_seconds: f64) -> (usize, usize) {
    let mk = |seed: u32, f: fn(&mut SiliconChannel)| -> SiliconChannel {
        let mut c = base.clone();
        c.seed = seed; c.burst_seed = seed ^ 0x51a3_9c7d;
        f(&mut c); c
    };
    let envs = [
        ("dark+bipolarPFM35mV", mk(0xf001, |c| { c.ambient = 0.2; c.poll_noise_rms = 0.003; c.pfm_spike_v = 0.035; })),
        ("triac-120Hz-40uA", mk(0xf002, |c| { c.ambient = 2.0; c.poll_noise_rms = 0.002; c.holdout = HoldoutInterferer::TriacDimmer { hz: 120.0, cut_frac: 0.50, peak_ua: 40.0 }; })),
        ("oled-240Hz-10%-6uA", mk(0xf003, |c| { c.pwm_hz = 240.0; c.pwm_duty = 0.10; c.pwm_ua = 6.0; c.poll_noise_rms = 0.002; })),
        ("led-1kHz-80%-10uA", mk(0xf004, |c| { c.pwm_hz = 1000.0; c.pwm_duty = 0.80; c.pwm_ua = 10.0; c.poll_noise_rms = 0.002; })),
        ("poissonPFM35mV+pink3mV", mk(0xf005, |c| { c.ambient = 3.0; c.poisson_pfm_v = 0.035; c.poisson_pfm_rate_hz = 15_000.0; c.pink_noise_rms = 0.003; })),
        ("highTrip2.475V+slowPad+95mV", mk(0xf006, |c| { c.pad.trip_v = 2.475; c.pad.capacitance_pf = 55.0; c.pad.r_pd_kohm = 80.0; c.ripple_v = 0.095; c.poll_noise_rms = 0.002; })),
        ("remotes-RC5+56kHz", mk(0xf007, |c| { c.poll_noise_rms = 0.002; c.holdout = HoldoutInterferer::RemoteRc5 { amp_ua: 200.0, burst_start: 5_000_000.0 }; })),
        ("faceID-200uA+daylight150uA", mk(0xf008, |c| { c.ambient = 150.0; c.faceid_ua = 200.0; c.poll_noise_rms = 0.0025; c.pfm_spike_v = 0.025; })),
    ];
    let cycles_each = (total_seconds / envs.len() as f64) * 240_000_000.0;
    let (total_false, total_obs, outside_false) = (AtomicUsize::new(0), AtomicUsize::new(0), AtomicUsize::new(0));
    std::thread::scope(|s| {
        for &(name, ref tmpl) in &envs {
            let (tf, to, of) = (&total_false, &total_obs, &outside_false);
            s.spawn(move || {
                let mut c = tmpl.clone();
                c.signal = 0.0; c.check_no_false_only = true; c.now = 10_000.0; c.last_v = c.pad.vdd_v;
                c.cal_phase = true; c.recharge_unfenced = fw.recharge_unfenced;
                let (cal, startup) = calibrate_channel(&mut c, fw);
                let mut dec = init_decoder_from_startup(&cal, &startup);
                c.cal_phase = false;
                let mut live_cal = InfraredCalibration::new(cal.floating_blocks);
                live_cal.ready = true;
                let (mut cpu1_blocks, mut pending_reconfig, mut pending_blocks) = (cal.floating_blocks, false, cal.floating_blocks);
                let mut batch = vec![InfraredObservation::default(); fw.capture_batch];
                let end_t = c.now + cycles_each;
                let (mut false_bytes, mut obs_count) = (0usize, 0usize);
                // FAR_DUMP=DIR writes DIR/<name>.far: a header (window, probe
                // duration and floating cycles, startup count), the startup
                // readings, then every traffic reading, 12 bytes each with the
                // window in place (see dump_far_record).
                let mut far_dump = std::env::var("FAR_DUMP").ok().map(|d| {
                    let mut f = std::io::BufWriter::new(std::fs::File::create(format!("{d}/{name}.far")).unwrap());
                    use std::io::Write;
                    for v in [cal.floating_blocks, u32::from(cal.probe_median_dur), u32::from(cal.probe_median_flt), startup.len() as u32] {
                        f.write_all(&v.to_le_bytes()).unwrap();
                    }
                    for o in &startup { dump_far_record(&mut f, o); }
                    f
                });
                while c.now < end_t {
                    if let HoldoutInterferer::RemoteRc5 { burst_start, .. } = &mut c.holdout {
                        if c.now > *burst_start + 28_800_000.0 { *burst_start = c.now + 240_000.0; }
                    }
                    let mut bflag = 0u8;
                    if pending_reconfig { cpu1_blocks = pending_blocks; bflag = INFRARED_OBSERVATION_RECONFIGURE; pending_reconfig = false; }
                    for slot in &mut batch { *slot = c.fast_measure_silicon(cpu1_blocks, fw.min_sample_cycles, fw.measurement_blocks); }
                    obs_count += batch.len();
                    batch[0].flags |= bflag;
                    if let Some(f) = far_dump.as_mut() { for o in &batch { dump_far_record(f, o); } }
                    drain_batch(&mut dec, &batch, &mut live_cal, &mut pending_reconfig, &mut pending_blocks, |_, b| {
                        if b.errors == 0 { false_bytes += 1; }
                    });
                }
                let gated = in_requirements(&c);
                if false_bytes != 0 { println!("  FAR {} [{name}]: {false_bytes} false bytes in {obs_count} obs", if gated { "FAIL" } else { "TELEMETRY" }); }
                if gated { tf.fetch_add(false_bytes, Ordering::Relaxed); } else { of.fetch_add(false_bytes, Ordering::Relaxed); }
                to.fetch_add(obs_count, Ordering::Relaxed);
            });
        }
    });
    let (fails, obs, outside) = (total_false.load(Ordering::Relaxed), total_obs.load(Ordering::Relaxed), outside_false.load(Ordering::Relaxed));
    println!("=== 6b. {total_seconds:.1}s Continuous Quiet FAR ({obs} obs, Box-Muller unbounded tails): {fails} false bytes in gated rooms, {outside} in telemetry rooms ===");
    (fails, outside)
}

/* =========================================================================
 * Suite 7: 10,000-Trial FS/SF Diode Bias MC + Sunlight Weak-Drive MC
 * ========================================================================= */

pub fn run_diode_monte_carlo(adc_err_mv: f64, adc_clip_mv: f64, fw: FwConsts) -> usize {
    let (mut seed, mut false_rev, mut missed_rev, trials) = (0x517c_c1b7u32, 0usize, 0usize, 5000usize);
    for reversed in [false, true] {
        for tr in 0..trials {
            let u = frand_u(&mut seed);
            let i_base = if u < 0.20 { 0.0 } else if u < 0.50 { 0.1 * 200.0_f64.powf(frand_u(&mut seed)) } else { 20.0 * 70.0_f64.powf(frand_u(&mut seed)) };
            let flk_hz = if (tr & 1) != 0 { 100.0 } else { 120.0 };
            let flk_depth = if frand_u(&mut seed) < 0.5 { 0.0 } else { frand_u(&mut seed) * 0.9 };
            let flk_phase = frand_u(&mut seed);
            let (r_pu, r_pd) = (25.0 + frand_u(&mut seed) * 65.0, 25.0 + frand_u(&mut seed) * 65.0);
            let (rc, vf_60, nvt, vdd) = (frand_u(&mut seed) * 450.0, 0.40 + frand_u(&mut seed) * 0.30, 0.026 + frand_u(&mut seed) * 0.022, 3.10 + frand_u(&mut seed) * 0.30);
            let adc_off_mv = (frand_u(&mut seed) * 2.0 - 1.0) * adc_err_mv;

            let (mut t_us, mut windows) = (0.0, [DiodeBiasWindow::default(); 3]);
            for (sweep, win) in windows.iter_mut().enumerate() {
                for step in 0..3usize {
                    let bias = if (sweep & 1) != 0 { 2 - step } else { step };
                    let (v_th, r_th) = match bias {
                        0 => (vdd, r_pu),
                        1 => (vdd * r_pd / (r_pu + r_pd), (r_pu * r_pd) / (r_pu + r_pd)),
                        _ => (0.0, r_pd),
                    };
                    t_us += 300.0;
                    let mut sum = 0i32;
                    for _ in 0..8 {
                        let i_ph = (i_base * (1.0 + flk_depth * fast_sin_turns(t_us * 1e-6 * flk_hz + flk_phase))).max(0.0);
                        let v_node = solve_diode_node_v(v_th, r_th, i_ph, rc, vf_60, nvt, reversed);
                        let mv = (v_node.max(0.0) * 1000.0).min(adc_clip_mv) + adc_off_mv + (frand_u(&mut seed) * 2.0 - 1.0) * 5.0;
                        sum += mv.round() as i32;
                        t_us += 31.0;
                    }
                    match bias { 0 => win.up = sum / 8, 1 => win.both = sum / 8, _ => win.down = sum / 8 }
                }
            }
            let res = unsafe { ir_diode_bias_state(windows.as_ptr()) };
            if !reversed && res == 2 {
                if false_rev < 3 { println!("  DIODE MC FALSE REV: I={i_base:.1}uA Rpu={r_pu:.1}k Rpd={r_pd:.1}k off={adc_off_mv:.1}mV w0=({},{},{})", windows[0].up, windows[0].both, windows[0].down); }
                false_rev += 1;
            } else if reversed && res != 2 {
                if missed_rev < 3 { println!("  DIODE MC MISSED REV: I={i_base:.1}uA Rpu={r_pu:.1}k Rpd={r_pd:.1}k off={adc_off_mv:.1}mV w0=({},{},{})", windows[0].up, windows[0].both, windows[0].down); }
                missed_rev += 1;
            }
        }
    }

    // Weak-drive sunlight vs. GND-short MC (modeling diode.c bias_and_drive_check() directly).
    // ESP32-S3 datasheet GPIO output driver impedance: CAP_0 ~320 Ohm, CAP_1 ~140 Ohm, CAP_2 ~75 Ohm, CAP_3 ~40 Ohm.
    let r_drv_base = match fw.diode_drive_cap {
        0 => 320.0,
        1 => 140.0,
        2 => 75.0,
        _ => 40.0,
    };
    let (mut sun_false_missing, mut short_missed) = (0usize, 0usize);
    for is_short in [false, true] {
        for _ in 0..trials {
            let vdd = 3.05 + frand_u(&mut seed) * 0.45;
            let v_ih = vdd * (0.25 + frand_u(&mut seed) * 0.50); // 0.25..0.75 VDD datasheet spread
            let r_drv = r_drv_base * (0.80 + frand_u(&mut seed) * 0.40);
            let adc_off_mv = (frand_u(&mut seed) * 2.0 - 1.0) * adc_err_mv;
            let v_node = if is_short {
                let r_short = frand_u(&mut seed) * 20.0; // 0..20 Ohm dead GND short
                vdd * r_short / (r_drv + r_short)
            } else {
                // Outdoor sunlight up to 3.5 mA on high-bin BPV10NF + loose Hat2 header contact 0..450 Ohm.
                let i_sun_a = frand_u(&mut seed) * 3.5e-3;
                let r_contact = frand_u(&mut seed) * 450.0;
                (vdd - i_sun_a * (r_drv + r_contact)).max(0.0)
            };
            let dig_high = v_node >= v_ih;
            let adc_mv = (v_node * 1000.0).min(adc_clip_mv) + adc_off_mv;
            let high = dig_high || adc_mv >= f64::from(fw.diode_drive_mv);
            if !is_short && !high {
                if sun_false_missing < 3 {
                    println!("  DIODE DRIVE SUN FALSE-BLOCK (CAP_{}, >={}mV): vdd={vdd:.2}V v_ih={v_ih:.2}V v_node={v_node:.2}V adc={adc_mv:.0}mV",
                             fw.diode_drive_cap, fw.diode_drive_mv);
                }
                sun_false_missing += 1;
            } else if is_short && high {
                if short_missed < 3 {
                    println!("  DIODE DRIVE MISSED GND SHORT (CAP_{}, >={}mV): vdd={vdd:.2}V v_node={v_node:.2}V adc={adc_mv:.0}mV",
                             fw.diode_drive_cap, fw.diode_drive_mv);
                }
                short_missed += 1;
            }
        }
    }
    println!(
        "=== 7. Diode MC (clip={adc_clip_mv:.0}mV, +/-{adc_err_mv:.0}mV): Bias {} trials [false_rev={false_rev} missed_rev={missed_rev}] | Weak-Drive CAP_{} (>={}mV) {} trials [sun_false_missing={sun_false_missing} short_missed={short_missed}] ===",
        trials * 2, fw.diode_drive_cap, fw.diode_drive_mv, trials * 2
    );
    false_rev + missed_rev + sun_false_missing + short_missed
}

/* =========================================================================
 * Suite 8: 3-Corner Assembly Lockstep (esp32sim infrared_measure.S vs fast_measure_silicon)
 * ========================================================================= */

/// Press the front button until the IR receiver opens. A press during boot can land
/// before the home screen takes input, and when that happens depends on the build.
fn open_receiver(rig: &mut Rig, opened_addr: u32) -> bool {
    for _ in 0..8 {
        rig.center().expect("open connect");
        for _ in 0..50 {
            rig.run(10).expect("open wait");
            if rig.machine.bus.read8(opened_addr).unwrap_or(0) != 0 {
                return true;
            }
        }
    }
    false
}

/// LOCKSTEP_PATHS=1: the sampler's registers at its path marks (infrared_measure.S):
/// the crossing (a9) and whether a reading was open (a4) where the trip is stored,
/// the merge decision (a4), and each release stamp (a8). From them, each trip's
/// cycles from crossing to the next release, by path: counted on the assembly,
/// not fitted to a period.
struct SamplerPaths {
    pcs: [u32; 3],
    events: std::rc::Rc<std::cell::RefCell<Vec<(u8, u32, u32)>>>,
}

impl esp_soc::Observer<esp32s3::S3> for SamplerPaths {
    fn name(&self) -> &'static str { "sampler-paths" }
    fn wants(&self) -> esp_soc::Wants { esp_soc::Wants::INSN }
    fn on_insn(&mut self, _cx: &esp_soc::Ctx, core: usize, cpu: &<esp32s3::S3 as esp_soc::Soc>::Core,
               _bus: &mut <esp32s3::S3 as esp_soc::Soc>::Bus, pc: u32) -> Option<esp_soc::Stop> {
        if core != 1 { return None; }
        let Some(k) = self.pcs.iter().position(|&p| p == pc) else { return None };
        let ar = |n: u32| cpu.ar[((cpu.windowbase * 4 + n) % 64) as usize];
        let e = match k {
            0 => (0u8, ar(8), 0),
            1 => (1u8, ar(9), ar(4) | (u32::from(ar(14) != 0) << 1)),
            _ => (2u8, ar(4), 0),
        };
        self.events.borrow_mut().push(e);
        None
    }
}

fn fw_batch() -> usize { stickwalker_e2e::pad_physics::FIRMWARE_CAPTURE_BATCH as usize }

/// Crossing-to-release cycles by path, from SamplerPaths' events: (folded into an
/// open reading, merge decided) -> sorted costs.
fn sampler_path_costs(ev: &[(u8, u32, u32)]) -> std::collections::BTreeMap<(bool, bool), Vec<u32>> {
    let mut out: std::collections::BTreeMap<(bool, bool), Vec<u32>> = Default::default();
    let mut i = 0;
    while i < ev.len() {
        if ev[i].0 != 1 { i += 1; continue; }
        let (cross, open) = (ev[i].1, ev[i].2 & 1 != 0);
        let dec = ev[i + 1..].iter().find(|e| e.0 == 2).map(|e| e.1 != 0);
        let rel = ev[i + 1..].iter().find(|e| e.0 == 0).map(|e| e.1);
        if let (Some(dec), Some(rel)) = (dec, rel) {
            out.entry((open, dec)).or_default().push(rel.wrapping_sub(cross));
        }
        i += 1;
    }
    for v in out.values_mut() { v.sort_unstable(); }
    out
}

fn lockstep_one(rom: &[u8], image: &[u8], elf: &[u8], fw: FwConsts, name: &str, pad: PadParams, amb: f64) -> usize {
    let mut rig = Rig::new(rom, image, true, false, 3910).expect("Rig::new");
    rig.machine.add_symbols(elf).expect("add_symbols");
    let path_events = std::rc::Rc::new(std::cell::RefCell::new(Vec::new()));
    if std::env::var_os("LOCKSTEP_PATHS").is_some() {
        let pcs = ["infrared_sampler_released", "infrared_sampler_crossed", "infrared_sampler_decided"]
            .map(|n| esp_soc::elf::parse(elf).ok().and_then(|e| e.by_name.get(n).copied()).unwrap_or(0));
        if pcs.iter().all(|&p| p != 0) {
            rig.machine.add_observer(Box::new(SamplerPaths { pcs, events: path_events.clone() }));
        } else {
            println!("  LOCKSTEP_PATHS: firmware has no sampler path marks");
        }
    }
    {
        let mut opt = rig.optics.borrow_mut();
        opt.path = PathModel::Nominal;
        opt.pad_override = Some(pad);
        opt.ambient_override_ua = Some(amb);
        opt.signal_override_ua = Some(28.5);
        opt.stress_seed = 0;
    }
    rig.run(2200).expect("boot");
    for _ in 0..80 {
        if rig.frame().iter().any(|&p| p != 0) { break; }
        rig.run(100).expect("home wait");
    }
    let rx_addr = rig.symbol("receiver").expect("receiver");
    let stream_addr = rig.symbol("capture_stream").expect("capture_stream");
    let opened_addr = rig.symbol("opened").expect("opened");
    let obs_ptr = rig.machine.bus.read32(stream_addr + 12).expect("obs_ptr");
    rig.optics.borrow_mut().timed = true;
    // Price Xtensa LX7 control-transfer latency on CPU1 so .S lockstep checks
    // real branch/loop latency (flt=456, gap>=3) against fast_measure_silicon.
    rig.machine.cores[1].price_control = true;
    if !open_receiver(&mut rig, opened_addr) {
        println!("  LOCKSTEP FAIL [{name}]: IR receiver never opened");
        return 1;
    }

    let mut obs = Vec::new();
    let mut settled_blocks = fw.initial_float_blocks;
    for _ in 0..80 {
        rig.run(25).expect("ir step");
        if rig.machine.bus.read8(opened_addr).unwrap_or(0) != 0 {
            let wc = rig.machine.bus.read32(rx_addr + 12).unwrap_or(0);
            if wc >= 4352 {
                // requested_floating_blocks is field #9 (offset 36) in struct Receiver.
                settled_blocks = rig.machine.bus.read32(rx_addr + 36).unwrap_or(fw.initial_float_blocks);
                for idx in 4200..4328u32 {
                    let a = obs_ptr + (idx & 8191) * 12;
                    obs.push(InfraredObservation {
                        end_cycle: rig.machine.bus.read32(a).unwrap_or(0),
                        duration: rig.machine.bus.read16(a + 4).unwrap_or(0),
                        flags: rig.machine.bus.read8(a + 6).unwrap_or(0),
                        sample_gap_cycles: rig.machine.bus.read8(a + 7).unwrap_or(0),
                        floating_blocks: rig.machine.bus.read16(a + 8).unwrap_or(0),
                        floating_cycles: rig.machine.bus.read16(a + 10).unwrap_or(0),
                    });
                }
                break;
            }
        }
    }
    {
        let ev = path_events.borrow();
        // The emulator's warm-up holds the boot's readings: count the last 4096 marks.
        let from = ev.len().saturating_sub(4096);
        for ((open, dec), v) in sampler_path_costs(&ev[from..]) {
            let pick = |q: usize| v[(v.len() - 1) * q / 100];
            println!("    paths [{name}] folded={open} merge_next={dec}: n={} crossing->release p5={} p50={} p95={}",
                     v.len(), pick(5), pick(50), pick(95));
        }
    }
    if obs.len() < 16 {
        println!("  LOCKSTEP FAIL [{name}]: no observations from esp32sim CPU1");
        return 1;
    }
    let median_u32 = |mut v: Vec<u32>| -> u32 { v.sort_unstable(); v[v.len() / 2] };
    let asm_dur = median_u32(obs.iter().map(|o| u32::from(o.duration)).collect());
    let asm_flt = median_u32(obs.iter().map(|o| u32::from(o.floating_cycles)).collect());
    let asm_gap = median_u32(obs.iter().map(|o| u32::from(o.sample_gap_cycles)).collect());
    let asm_per = median_u32(obs.windows(2).map(|w| w[1].end_cycle.wrapping_sub(w[0].end_cycle)).collect());

    // Honest non-circular lockstep: run fast_measure_silicon at real-silicon
    // min_gap_cycles (3), NEVER copying asm_gap from esp32sim. With aligned LX7
    // LOOP setup priced at 2 cycles in esp32sim, both .S and fast_measure_silicon
    // must lockstep on dur, flt, gap=3, and per.
    let mut fast = SiliconChannel {
        pad, ambient: amb, bursty_stalls: false, now: 10_000.0, last_v: pad.vdd_v,
        ..Default::default()
    };
    let fast_obs: Vec<_> = (0..128)
        .map(|_| fast.fast_measure_silicon(settled_blocks, fw.min_sample_cycles, fw.measurement_blocks))
        .collect();
    let f_dur = median_u32(fast_obs.iter().map(|o| u32::from(o.duration)).collect());
    let f_flt = median_u32(fast_obs.iter().map(|o| u32::from(o.floating_cycles)).collect());
    let f_gap = median_u32(fast_obs.iter().map(|o| u32::from(o.sample_gap_cycles)).collect());
    let f_per = median_u32(fast_obs.windows(2).map(|w| w[1].end_cycle.wrapping_sub(w[0].end_cycle)).collect());

    let d_dur = asm_dur.abs_diff(f_dur);
    let d_flt = asm_flt.abs_diff(f_flt);
    let d_gap = asm_gap.abs_diff(f_gap);
    let d_per = asm_per.abs_diff(f_per);
    // A crossing at the pull-down switch or the final floating read is bounded by the
    // reads around the switch, so its gap is wider and the sampler reports it a few
    // cycles more conservatively than the model.
    // A merged reading sums its trips' gaps: judge one trip's.
    let trips = median_u32(obs.iter().map(|o| u32::from((o.flags >> 3) & 7) + 1).collect());
    let f_trips = median_u32(fast_obs.iter().map(|o| u32::from((o.flags >> 3) & 7) + 1).collect());
    let trip_gap = asm_gap / trips;
    let transition = trip_gap > 4;
    // A crossing at the first floating read reports the interval since the release
    // write, a trip's duration and three cycles.
    let first_read = asm_flt / trips <= 16;
    let gap_realistic = trips == f_trips && trip_gap >= 2
        && trip_gap <= if transition || first_read { 16 } else { 4 };
    // Reading by reading: how many trips each slot of a batch merged. The sampler
    // never merges in a batch's last slot, so the model must place its single trips
    // where the assembly does. Both sequences start at a batch's first slot.
    let batch = fw_batch();
    let by_slot = |v: &[InfraredObservation]| -> Vec<u32> {
        let mut t = vec![0u32; batch];
        for (i, o) in v.iter().enumerate() { t[i % batch] += u32::from((o.flags >> 3) & 7) + 1; }
        t.iter().map(|&x| (x * 8 + (v.len() / batch) as u32 / 2) / (v.len() / batch) as u32).collect()
    };
    let (a_slots, f_slots) = (by_slot(&obs), by_slot(&fast_obs));
    // Mean trips per slot, in eighths: within half a trip at every slot.
    let slots_ok = a_slots.iter().zip(&f_slots).all(|(a, f)| a.abs_diff(*f) <= 4);
    if !slots_ok || std::env::var_os("LOCKSTEP_PATHS").is_some() {
        println!("    slots [{name}] trips x8 by batch slot: .S {a_slots:?} vs fast {f_slots:?}");
    }
    let ok = slots_ok && gap_realistic && d_dur <= 6 && d_flt <= 4 && d_gap <= if transition { 4 } else { 1 } && d_per <= 8;
    println!(
        "  Lockstep [{name}] (blocks={settled_blocks}, trips={trips}/{f_trips}): {} | .S(dur={asm_dur},flt={asm_flt},gap={asm_gap},per={asm_per}) vs fast(dur={f_dur},flt={f_flt},gap={f_gap},per={f_per}) | d=({d_dur},{d_flt},{d_gap},{d_per})",
        if ok { "PASS" } else { "DIVERGED" }
    );
    usize::from(!ok)
}

pub fn run_assembly_lockstep(rom_path: &Path, fw_dir: &Path, fw: FwConsts) -> usize {
    let Ok(rom) = fs::read(rom_path) else {
        println!("=== 8. Assembly Lockstep: SKIP (no ROM) ===");
        return 0;
    };
    let mut image = vec![0xffu8; 8 << 20];
    for (off, rel) in [(0usize, "bootloader/bootloader.bin"), (0x8000, "partition_table/partition-table.bin"), (0x10000, "stickwalker.bin")] {
        let Ok(data) = fs::read(fw_dir.join(rel)) else {
            println!("=== 8. Assembly Lockstep: SKIP (missing {rel}) ===");
            return 0;
        };
        image[off..off + data.len()].copy_from_slice(&data);
    }
    let Ok(elf) = fs::read(fw_dir.join("stickwalker.elf")) else {
        println!("=== 8. Assembly Lockstep: SKIP (missing ELF) ===");
        return 0;
    };
    println!("=== 8. Assembly Lockstep (esp32sim infrared_measure.S vs fast_measure_silicon) ===");
    let nom = PadParams::default();
    let slow = PadParams { capacitance_pf: 60.0, r_pd_kohm: 80.0, r_pu_kohm: 80.0, trip_v: 1.00, ..nom };
    let fast_pd = PadParams { capacitance_pf: 19.0, r_pd_kohm: 25.0, trip_v: 1.55, ..nom };
    lockstep_one(&rom, &image, &elf, fw, "pulled-nominal", nom, 1.5)
        + lockstep_one(&rom, &image, &elf, fw, "floating-daylight", nom, 160.0)
        // Brighter light merges three trips and more, folding trips that continue.
        + lockstep_one(&rom, &image, &elf, fw, "floating-bright", nom, 600.0)
        + lockstep_one(&rom, &image, &elf, fw, "floating-glare", nom, 5000.0)
        + lockstep_one(&rom, &image, &elf, fw, "slow-pad-direct-pulled", slow, 0.5)
        // Ambient that brings the crossing to the pull-down switch: just after it, and
        // at the last floating read before it.
        + lockstep_one(&rom, &image, &elf, fw, "pull-transition", fast_pd, 15.5)
        + lockstep_one(&rom, &image, &elf, fw, "final-floating-read", fast_pd, 16.0)
}

/// Counts sorted largest first: (instructions by name, traps by kind).
type CensusCounts = (Vec<(u64, String)>, Vec<(u64, String)>);

/// HEADROOM_BLOCKS=1: CPU0 instructions by function and traps by kind while armed.
struct Cpu0Census {
    armed: std::rc::Rc<std::cell::Cell<bool>>,
    insns: std::collections::BTreeMap<String, u64>,
    traps: std::collections::BTreeMap<String, u64>,
    shared: std::rc::Rc<std::cell::RefCell<CensusCounts>>,
}

impl esp_soc::Observer<esp32s3::S3> for Cpu0Census {
    fn name(&self) -> &'static str { "cpu0-census" }
    fn wants(&self) -> esp_soc::Wants { esp_soc::Wants::BLOCK | esp_soc::Wants::TRAP | esp_soc::Wants::TRAP_PC }
    fn on_block(&mut self, cx: &esp_soc::Ctx, core: usize, pc: u32, insns: u32) {
        if core == 0 && self.armed.get() {
            *self.insns.entry(cx.sym(pc).split('+').next().unwrap_or("").to_string()).or_default() += u64::from(insns);
            if std::env::var_os("HEADROOM_BLOCK_PCS").is_some() {
                *self.insns.entry(format!("@{pc:08x}")).or_default() += u64::from(insns);
            }
        }
    }
    fn on_trap(&mut self, cx: &esp_soc::Ctx, core: usize, _cpu: &<esp32s3::S3 as esp_soc::Soc>::Core, pc: u32, trap: &emu_core::core::Trap) {
        if core == 0 && self.armed.get() {
            *self.traps.entry(format!("{trap:?} in {}", cx.sym(pc).split('+').next().unwrap_or(""))).or_default() += 1;
        }
    }
    fn report(&mut self, _cx: &esp_soc::Ctx) -> String {
        let mut a: Vec<_> = self.insns.iter().map(|(k, v)| (*v, k.clone())).collect();
        a.sort_by_key(|x| std::cmp::Reverse(x.0));
        let mut b: Vec<_> = self.traps.iter().map(|(k, v)| (*v, k.clone())).collect();
        b.sort_by_key(|x| std::cmp::Reverse(x.0));
        *self.shared.borrow_mut() = (a, b);
        String::new()
    }
}

#[allow(clippy::too_many_arguments)]
fn daylight_headroom_one(
    rom: &[u8],
    image: &[u8],
    elf: &[u8],
    name: &str,
    pad: PadParams,
    amb: f64,
    sig: f64,
    frame: &[u8],
) -> usize {
    let mut rig = Rig::new(rom, image, true, false, 3910).expect("rig");
    rig.machine.add_symbols(elf).expect("symbols");
    {
        let mut opt = rig.optics.borrow_mut();
        opt.path = PathModel::Daylight;
        opt.pad_override = Some(pad);
        opt.ambient_override_ua = Some(amb);
        opt.signal_override_ua = Some(sig);
        opt.stress_seed = 1;
    }
    rig.run(2200).expect("boot");
    for _ in 0..80 {
        if rig.frame().iter().any(|&p| p != 0) { break; }
        rig.run(100).expect("home wait");
    }
    // Match sdkconfig's actual ESP32-S3 I-cache geometry (16 KB, 8-way, 32 B lines;
    // conservative unified bound vs split 16 KB I + 32 KB D) and GD25Q64E QIO 80 MHz
    // 32-byte line-fill latency (~60 cyc cmd/addr/dummy + 192 cyc transfer = 252 cyc).
    let s3_flash_cache = esp32s3::approximate_cache::CacheConfig {
        capacity_bytes: 16384,
        line_bytes: 32,
        ways: 8,
        hit_cycles: 0,
        fill_cycles: 252,
        writeback_cycles: 96,
    };
    rig.machine.bus.enable_approximate_cache(s3_flash_cache);
    rig.machine.bus.set_approximate_cache_fast_internal(true);
    let rx_addr = rig.symbol("receiver").expect("receiver");
    let opened_addr = rig.symbol("opened").expect("opened");
    let ovf_cnt_addr = rig.symbol("session_overflows").expect("session_overflows");
    rig.optics.borrow_mut().timed = true;
    // Price Xtensa LX7 control-transfer latency on BOTH CPU0 and CPU1 so daylight
    // throughput headroom reflects realistic branch/loop latency on the decoder core.
    rig.machine.cores[0].price_control = true;
    rig.machine.cores[1].price_control = true;
    if let Ok(dir) = std::env::var("HANG_SNAP") { rig.snapshot(std::path::Path::new(&dir), "before-open").ok(); }
    if std::env::var_os("HANG_TRACE").is_some() {
        rig.center().expect("press");
        let mut seen: Vec<String> = Vec::new();
        for _ in 0..600 {
            rig.run(1).expect("trace");
            for c in 0..2 {
                let pc = rig.machine.cores[c].pc;
                let n = rig.machine.symbols.range(..=pc).next_back().map(|(_, n)| n.clone()).unwrap_or_default();
                let tag = format!("cpu{c}:{n}");
                if !seen.contains(&tag) { seen.push(tag); }
            }
        }
        println!("    trace: {}", seen.join(" "));
    }
    let opened_ok = open_receiver(&mut rig, opened_addr);
    if let Ok(dir) = std::env::var("HANG_SNAP") { rig.snapshot(std::path::Path::new(&dir), "after-open").ok(); }
    if !opened_ok {
        println!("  HEADROOM FAIL [{name}]: IR receiver never opened (home screen drawn: {})", rig.frame().iter().any(|&p| p != 0));
        {
            for n in ["session_started", "session_diode_icon", "transmitter_enabled", "eeprom_owner", "ir_failed"] {
                if let Ok(a) = rig.symbol(n) { let v = rig.machine.bus.read8(a).ok(); println!("    {n}={v:?}"); }
            }
            let wt = rig.symbol("worker_task").ok();
            let b = &mut rig.machine.bus;
            let (r0, r1, r2) = (b.read32(rx_addr).ok(), b.read32(rx_addr + 4).ok(), b.read32(rx_addr + 8).ok());
            let wv = wt.and_then(|a| b.read32(a).ok());
            println!("    receiver: requested={r0:?} actual={r1:?} init_failed={r2:?} worker_task={wv:?} rx@{rx_addr:#x}");
        }
        for _ in 0..6 {
            rig.run(5).expect("stuck");
            let pc0 = rig.machine.cores[0].pc;
            let name = rig.machine.symbols.range(..=pc0).next_back().map(|(_, n)| n.clone()).unwrap_or_default();
            let pc1 = rig.machine.cores[1].pc;
            let name1 = rig.machine.symbols.range(..=pc1).next_back().map(|(_, n)| n.clone()).unwrap_or_default();
            println!("    stuck: cpu0={name} cpu1={name1}");
        }
        return 1;
    }
    // Wait for initial probe TX + noise measurement to settle, then inject a full
    // 136-byte packet with 50% zero bits and sample ring backlog every 1 ms.
    if std::env::var_os("HEADROOM_SETTLE_CURVE").is_some() {
        // Debugging aid: the ring backlog each ms while the receiver settles.
        let mut c = String::new();
        for _ in 0..20 {
            rig.run(1).expect("settle");
            let w = rig.machine.bus.read32(rx_addr + 12).unwrap_or(0);
            let r = rig.machine.bus.read32(rx_addr + 16).unwrap_or(0);
            c += &format!(" {}", w.wrapping_sub(r));
        }
        println!("    settle curve:{c}");
    } else {
        rig.run(20).expect("settle");
    }
    // Debugging aid: the firmware decoder's background and noise state (offsets of
    // InfraredDecoder's r_bg ... noise_m999, the same on both targets).
    if std::env::var_os("HEADROOM_NOISE").is_some() {
        if let Ok(a) = rig.symbol("decoder") {
            let w: Vec<i32> = (0..10).map(|k| rig.machine.bus.read32(a + 12 + 4 * k).unwrap_or(0) as i32).collect();
            println!("    noise: r_bg={} q_v={} thresh={} q999={} slot={} s999={} n999={} m999={}",
                     w[0], w[2], w[3], w[4] >> 6, w[5], w[6] >> 6, w[7] >> 6, w[8] >> 6);
        }
    }
    let inject_at = rig.machine.bus.cycles + 240_000;
    rig.optics.borrow_mut().illuminate(frame, inject_at);
    let mut curve = String::new();
    let census_armed = std::rc::Rc::new(std::cell::Cell::new(false));
    let census_out = std::rc::Rc::new(std::cell::RefCell::new((Vec::new(), Vec::new())));
    let census = std::env::var_os("HEADROOM_BLOCKS").is_some();
    if census {
        rig.machine.add_observer(Box::new(Cpu0Census {
            armed: census_armed.clone(),
            insns: Default::default(),
            traps: Default::default(),
            shared: census_out.clone(),
        }));
    }
    // Readings the decoder actually consumed: an overflow advances the read count past
    // discarded readings, so it would overstate the work done.
    // Absent before the headroom telemetry (0.2.0); only the census reads it.
    let decoded_addr = rig.symbol("session_decoded_observations").ok();
    let census_rc0 = decoded_addr.map_or(0, |a| rig.machine.bus.read32(a).unwrap_or(0));
    // A measurement firmware (IR_COST_BUILD=1 tools/build.sh) counts the decoder's work.
    let cost_addr = rig.symbol("ir_cost_counters").ok();
    let read_cost = |rig: &mut Rig, a: u32| -> [u64; 6] {
        let mut c = [0u64; 6];
        for (k, v) in c.iter_mut().enumerate() {
            let lo = rig.machine.bus.read32(a + 8 * k as u32).unwrap_or(0) as u64;
            let hi = rig.machine.bus.read32(a + 8 * k as u32 + 4).unwrap_or(0) as u64;
            *v = lo | hi << 32;
        }
        c
    };
    let cost0 = cost_addr.map(|a| read_cost(&mut rig, a));
    census_armed.set(census);
    let mut depth_max = 0i32;

    let fills_before = rig.machine.bus.approximate_cache_stats().map_or(0, |s| s.line_fills);
    let wc0 = rig.machine.bus.read32(rx_addr + 12).unwrap_or(0);
    let rc0 = rig.machine.bus.read32(rx_addr + 16).unwrap_or(0);
    let pre_backlog = wc0.wrapping_sub(rc0);
    let mut peak_backlog = 0u32;
    let profile = std::env::var("HEADROOM_PROFILE").is_ok();
    let mut hist: std::collections::BTreeMap<(usize, String), u32> = Default::default();
    for ms in 0..35usize {
        if profile {
            for _ in 0..1000 {
                rig.machine.max_cycles = rig.machine.bus.cycles + 240;
                let _ = rig.machine.run(u64::MAX);
                let pc = rig.machine.cores[0].pc;
                let name = rig.machine.symbols.range(..=pc).next_back().map(|(_, n)| n.clone()).unwrap_or_default();
                *hist.entry((ms / 5, name)).or_default() += 1;
            }
        } else if let Ok(step) = std::env::var("HEADROOM_STEP") {
            // Host step size must not change the result; this reproduces it when it does.
            let step: u64 = step.parse().unwrap();
            let end = rig.machine.bus.cycles + 240_000;
            while rig.machine.bus.cycles < end {
                rig.machine.max_cycles = (rig.machine.bus.cycles + step).next_multiple_of(esp_soc::machine::HORIZON_GRID).min(end);
                let _ = rig.machine.run(u64::MAX);
            }
        } else {
            rig.run(1).expect("rx step");
            rig.log_observations();
            if std::env::var("HEADROOM_IPC").is_ok() {
                thread_local! { static LAST: std::cell::Cell<(u64, u64, u32)> = const { std::cell::Cell::new((0, 0, 0)) }; }
                let insns = rig.machine.cores[0].insn_count;
                let cycles = rig.machine.bus.cycles;
                let rc = rig.machine.bus.read32(rx_addr + 16).unwrap_or(0);
                let (li, lc, lr) = LAST.with(|l| l.get());
                if li != 0 && rc != lr {
                    let n = f64::from(rc.wrapping_sub(lr));
                    println!("    {ms}ms cpu0 {:.0} insns/obs {:.0} cycles/obs over {n} obs", (insns - li) as f64 / n, (cycles - lc) as f64 / n);
                }
                LAST.with(|l| l.set((insns, cycles, rc)));
            }
            if std::env::var("HEADROOM_PC").is_ok() {
                let pc0 = rig.machine.cores[0].pc;
                let name = rig.machine.symbols.range(..=pc0).next_back().map(|(_, n)| n.clone()).unwrap_or_default();
                let pc1 = rig.machine.cores[1].pc;
                let name1 = rig.machine.symbols.range(..=pc1).next_back().map(|(_, n)| n.clone()).unwrap_or_default();
                println!("    {ms}ms cpu0={name} cpu1={name1}");
            }
        }
        let wc = rig.machine.bus.read32(rx_addr + 12).unwrap_or(0);
        let rc = rig.machine.bus.read32(rx_addr + 16).unwrap_or(0);
        peak_backlog = peak_backlog.max(wc.wrapping_sub(rc));
        if let Ok(a) = rig.symbol("trace_rx_peak_depth") { depth_max = depth_max.max(rig.machine.bus.read32(a).unwrap_or(0) as i32); }
        curve.push_str(&format!(" {}", wc.wrapping_sub(rc)));
    }
    if std::env::var("HEADROOM_CURVE").is_ok() { println!("    curve:{curve}"); }
    if census {
        census_armed.set(false);
        let consumed = f64::from(decoded_addr.map_or(0, |a| rig.machine.bus.read32(a).unwrap_or(0)).wrapping_sub(census_rc0)).max(1.0);
        let _ = rig.machine.reports();
        let (insns, traps) = census_out.borrow().clone();
        let total: u64 = insns.iter().map(|x| x.0).sum();
        println!("    CPU0 {:.0} insns/obs over {consumed} obs", total as f64 / consumed);
        if let (Some(a), Some(c0)) = (cost_addr, cost0) {
            let c1 = read_cost(&mut rig, a);
            let d: Vec<u64> = (0..6).map(|k| c1[k] - c0[k]).collect();
            println!("    work: readings={} decides={} fits={} visits={} tracked={} tracked_fits={}", d[0], d[1], d[2], d[3], d[4], d[5]);
        }
        for (n, name) in insns.iter().take(std::env::var("HEADROOM_BLOCK_PCS").ok().map_or(14, |v| v.parse().unwrap_or(60))) { println!("      {:6.1} insns/obs  {name}", *n as f64 / consumed); }
        for (n, name) in traps.iter().take(8) { println!("      {:6.2} traps/obs  {name}", *n as f64 / consumed); }
    }
    println!("    peak_depth={depth_max}");
    if profile {
        for win in 0..7usize {
            let mut v: Vec<_> = hist.iter().filter(|((w, _), _)| *w == win).map(|((_, n), c)| (*c, n.clone())).collect();
            v.sort_by_key(|a| std::cmp::Reverse(a.0));
            let top: Vec<String> = v.iter().take(6).map(|(c, n)| format!("{n}:{c}")).collect();
            println!("    {}-{}ms: {}", win * 5, win * 5 + 5, top.join("  "));
        }
    }
    let fills_rx = rig.machine.bus.approximate_cache_stats().map_or(0, |s| s.line_fills) - fills_before;
    let session_ovf = rig.machine.bus.read16(ovf_cnt_addr).unwrap_or(0);
    let pct = (f64::from(peak_backlog) / 8192.0) * 100.0;
    let growth = peak_backlog.saturating_sub(pre_backlog);
    let implied_c = 243.0 * (1.0 + f64::from(growth) / 11_660.0);
    // docs/infrared-requirements.md: the ring stays under half full, so the rest of
    // the firmware's preemption has room; losing observations fails outright.
    let ok = session_ovf == 0 && peak_backlog < 4096;
    // Sunlight past the 160 uA gate (docs/infrared-requirements.md) is telemetry.
    let gated = amb <= 160.0;
    if gated { println!("REPORT cpu.{name}.peak_pct={pct:.1} gate<50"); } else { println!("REPORT cpu.{name}.peak_pct={pct:.1}"); }
    println!(
        "  CPU0-priced headroom [{name}]: {} | peak={peak_backlog}/8192 ({pct:.1}%) pre={pre_backlog} c~{implied_c:.0}cyc/obs fills={fills_rx} session_ovf={session_ovf}",
        if ok { "PASS" } else if gated { "FAIL" } else { "TELEMETRY" }
    );
    usize::from(!ok && gated)
}

/// The pad corners the requirements accept: trip at the S3's V_IL and V_IH, and
/// 9 and 30 pF of pin plus diode.
pub fn daylight_pad_corners() -> [(&'static str, PadParams); 4] {
    let day = PadParams::default();
    [
        ("trip0.825", PadParams { trip_v: 0.825, ..day }),
        ("trip2.475", PadParams { trip_v: 2.475, ..day }),
        ("C9", PadParams { capacitance_pf: 9.0, ..day }),
        ("C30", PadParams { capacitance_pf: 30.0, ..day }),
    ]
}

pub fn run_cpu0_priced_daylight_headroom(rom_path: &Path, fw_dir: &Path) -> usize {
    let Ok(rom) = fs::read(rom_path) else {
        println!("=== 8b. CPU0-Priced Daylight Headroom: SKIP (no ROM) ===");
        return 0;
    };
    let mut image = vec![0xffu8; 8 << 20];
    for (off, rel) in [(0usize, "bootloader/bootloader.bin"), (0x8000, "partition_table/partition-table.bin"), (0x10000, "stickwalker.bin")] {
        let Ok(data) = fs::read(fw_dir.join(rel)) else {
            println!("=== 8b. CPU0-Priced Daylight Headroom: SKIP (missing {rel}) ===");
            return 0;
        };
        image[off..off + data.len()].copy_from_slice(&data);
    }
    let Ok(elf) = fs::read(fw_dir.join("stickwalker.elf")) else {
        println!("=== 8b. CPU0-Priced Daylight Headroom: SKIP (missing ELF) ===");
        return 0;
    };
    println!("=== 8b. CPU0-Priced Daylight/Sunlight Ring Headroom (cores[0..2].price_control=true, <50% gate) ===");
    let day = PadParams::default();
    let sun_ht = PadParams {
        trip_v: 2.10, contact_ohm: 400.0, ..day
    };
    let rnd: Vec<u8> = (0..136u8).map(|i| (i.wrapping_mul(53).wrapping_add(0x3a)) ^ 0xaa).collect();
    let mut f = 0;
    let exploring = ["HEADROOM_SIGS", "HEADROOM_AMB", "HEADROOM_LENS", "HEADROOM_WIRES"]
        .iter()
        .chain(&["HEADROOM_PAD"])
        .any(|v| std::env::var_os(v).is_some());
    if !exploring {
        // The longest packet (136 bytes) in the dark, room light and daylight, from a
        // moderate signal to a close-range one (the Ascrex failure was dark, close and
        // clean), plus a sunlit high-trip pad.
        for (amb, sig) in [(1.5, 80.0), (1.5, 10_000.0), (20.0, 80.0), (20.0, 500.0), (20.0, 2000.0), (160.0, 80.0), (160.0, 500.0)] {
            f += daylight_headroom_one(&rom, &image, &elf, &format!("amb{amb}-sig{sig}"), day, amb, sig, &rnd);
        }
        // Daylight at the pad's corners (docs/infrared-requirements.md): the trip
        // voltage sets each reading's charge and the capacitance its length, so
        // both move the reading rate the decoder must keep up with.
        for (name, pad) in daylight_pad_corners() {
            for sig in [80.0, 500.0] {
                f += daylight_headroom_one(&rom, &image, &elf, &format!("amb160-sig{sig}-{name}"), pad, 160.0, sig, &rnd);
            }
        }
        return f + daylight_headroom_one(&rom, &image, &elf, "sun-contact-high-trip-180uA", sun_ht, 180.0, 80.0, &rnd);
    }
    // Exploration: HEADROOM_AMB, HEADROOM_SIGS, HEADROOM_LENS and HEADROOM_WIRES (hex byte or "rnd").
    let amb: f64 = std::env::var("HEADROOM_AMB").ok().and_then(|v| v.parse().ok()).unwrap_or(160.0);
    // HEADROOM_PAD=trip0.825 (or any name daylight_pad_corners() gives) prices that pad.
    let day = std::env::var("HEADROOM_PAD").ok()
        .and_then(|n| daylight_pad_corners().into_iter().find(|(name, _)| *name == n).map(|(_, p)| p))
        .unwrap_or(day);
    let sigs: Vec<f64> = std::env::var("HEADROOM_SIGS").ok().map(|v| v.split(',').map(|x| x.parse().unwrap()).collect()).unwrap_or(vec![80.0]);
    let lens: Vec<usize> = std::env::var("HEADROOM_LENS").ok().map(|v| v.split(',').map(|x| x.parse().unwrap()).collect()).unwrap_or(vec![136]);
    let wires: Vec<String> = std::env::var("HEADROOM_WIRES").ok().map(|v| v.split(',').map(String::from).collect()).unwrap_or(vec!["rnd".into()]);
    for &sig in &sigs { for &len in &lens { for w in &wires {
        let frame: Vec<u8> = match w.as_str() {
            "rnd" => rnd[..len].to_vec(),
            hex => vec![u8::from_str_radix(hex, 16).unwrap(); len],
        };
        f += daylight_headroom_one(&rom, &image, &elf, &format!("amb{amb}-sig{sig}-len{len}-wire{w}"), day, amb, sig, &frame);
    }}}
    f
}
