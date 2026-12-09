//! Dual-core silicon channel runner, honest physical-cliff classifier, and parallel job pool.

use crate::ffi::{ir_cal_adapt, ir_cal_finish_probe, ir_cal_observe, Decoder, FwConsts};
use stickwalker_e2e::pad_physics::{
    step_pad_voltage, HoldoutInterferer, InfraredCalibration, InfraredDecodedByte,
    InfraredObservation, PayloadMode, ScaledPulse, SiliconChannel, INFRARED_ERROR_ACQUISITION_GAP,
    INFRARED_OBSERVATION_REARM, INFRARED_OBSERVATION_RECONFIGURE,
};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Mutex;

/// Quiet readings whose normalized duration spreads more than this are too
/// noisy for any decoder to frame bytes in: the case falsifies, not gates.
const MAX_QUIET_VARIATION: u32 = 128;

#[derive(Clone, Copy, Default)]
pub struct EnclosureStats {
    pub quiet_span_max: u32,
    pub bus_flt_spread: u32,
    pub bus_gap_max: u32,
    pub recovery_depth_max: u32,
    pub weak_dip_min: u32,
}

impl EnclosureStats {
    pub fn new() -> Self { Self { weak_dip_min: u32::MAX, ..Default::default() } }
    pub fn merge(&mut self, o: &Self) {
        self.quiet_span_max = self.quiet_span_max.max(o.quiet_span_max);
        self.bus_flt_spread = self.bus_flt_spread.max(o.bus_flt_spread);
        self.bus_gap_max = self.bus_gap_max.max(o.bus_gap_max);
        self.recovery_depth_max = self.recovery_depth_max.max(o.recovery_depth_max);
        self.weak_dip_min = self.weak_dip_min.min(o.weak_dip_min);
    }
}

#[derive(Clone, Copy)]
pub struct RunOutcome {
    pub errors: u32,
    pub wrong_silent: u32,
    pub reconfigures: u32,
}

pub fn fill_payload(len: usize, mode: PayloadMode, seed: u32) -> Vec<u8> {
    (0..len).map(|i| match mode {
        PayloadMode::Byte0x55 => 0xff,
        PayloadMode::Byte0xAA => 0x00,
        PayloadMode::Alt => if (i & 1) != 0 { 0x00 } else { 0xff },
        PayloadMode::Probe => 0xfc ^ 0xaa,
        PayloadMode::All256 => i as u8,
        PayloadMode::Prng => (i as u32 * 73 + seed) as u8,
    }).collect()
}

pub fn emit_bytes(c: &mut SiliconChannel, bytes: &[u8], start: f64, droop: f64) {
    let jmax = if c.edge_jitter_cycles > 0.0 { c.edge_jitter_cycles } else { 24.0 };
    let mut byte_t = start;
    let denom = bytes.len().saturating_sub(1).max(1) as f64;
    for (i, &byte) in bytes.iter().enumerate() {
        let mut scale = 1.0 - droop * (i as f64 / denom);
        if c.approach_from_ua > 0.0 && c.signal > 0.0 {
            scale *= (c.approach_from_ua + (c.signal - c.approach_from_ua) * (i as f64 / denom)) / c.signal;
        }
        let serial = 0x200u32 | (u32::from(byte) << 1);
        for bit in 0..10u32 {
            if (serial & (1u32 << bit)) == 0 {
                let u = ((c.rng_u32() & 0xffff) as f64 / 32767.5) - 1.0;
                let on = byte_t + f64::from(bit) * c.bit + u * jmax;
                c.pulses.push(ScaledPulse { on, off: on + c.width, peak_ua: c.signal * scale });
            }
        }
        byte_t += 10.0 * c.bit;
        if c.inter_byte_gap_us > 0.0 && i + 1 < bytes.len() {
            let frac = 0.25 + 0.75 * ((c.rng_u32() & 0xff) as f64 / 255.0);
            byte_t += c.inter_byte_gap_us * frac * 240.0;
        }
    }
}

/// Decoder-independent first-principles physical observability check.
/// Uses `p75` across 32 quiet windows (not worst-of-32) so sparse PFM spikes
/// cannot inflate `noise_pp` to excuse physically decodable channels.
pub fn channel_beyond_physical_cliff(mut c: SiliconChannel, fw: FwConsts) -> u32 {
    c.cal_phase = false; c.use_startup_ambient = false; c.mid_packet_step = false;
    c.lull_phase = false; c.shift = 0.0; c.shift_cycles = 0.0;
    c.pulses.clear(); c.cursor = 0; c.now = 10_000.0; c.last_v = c.pad.vdd_v;
    c.bursty_stalls = false;

    // 1. Nyquist bit-aliasing cliff from true physical pulled discharge time.
    let (mut v, mut rc) = (c.pad.vdd_v, 0.0);
    let amb = c.ambient.max(0.02);
    while v > c.pad.trip_v && rc < 4000.0 {
        v = step_pad_voltage(&c.pad, v, 2.0, amb, true);
        rc += 2.0;
    }
    if rc + 68.0 > c.bit - c.width { return 1; }

    // 2. Recovery-tail saturation cliff.
    let mut clean = c.clone();
    clean.poll_noise_rms = 0.0; clean.pink_noise_rms = 0.0; clean.ripple_v = 0.0;
    clean.pfm_spike_v = 0.0; clean.post_tx_pfm_v = 0.0; clean.poisson_pfm_v = 0.0;
    let mut cal = InfraredCalibration::new(fw.initial_float_blocks);
    for _ in 0..64 {
        if cal.ready { break; }
        let (mut longest, mut deadzone) = (0u32, true);
        for _ in 0..8 {
            let o = clean.fast_measure_silicon(cal.floating_blocks, fw.min_sample_cycles, fw.measurement_blocks);
            longest = longest.max(u32::from(o.duration));
            if o.floating_cycles == 0 || o.duration > o.floating_cycles + 10 { deadzone = false; }
        }
        unsafe { ir_cal_observe(&mut cal, longest, deadzone) };
    }
    let float_cyc = if cal.floating_blocks > 0 { f64::from(cal.floating_blocks) * 36.0 + 18.0 } else { 18.0 };
    let sat_ua = c.pad.capacitance_pf * (c.pad.vdd_v - c.pad.trip_v) * 240.0 / float_cyc;
    for (share, tau) in [(c.tail1, c.tau1), (c.tail2, c.tau2)] {
        if share > 0.0 && tau > 0.0 {
            let start = c.signal * share;
            if start > sat_ua && tau * (start / sat_ua).ln() + c.width > c.bit - 40.0 { return 1; }
        }
    }

    // 3. Information-theoretic SNR cliff at flicker crest.
    let mut crest = clean;
    if c.flicker_pp_ua > 0.0 { crest.ambient += 0.5 * c.flicker_pp_ua; crest.flicker_pp_ua = 0.0; }
    let quiet = crest.fast_measure_silicon(cal.floating_blocks, fw.min_sample_cycles, fw.measurement_blocks);
    if (quiet.flags & INFRARED_ERROR_ACQUISITION_GAP) != 0 { return 0; }
    let rel0 = ((crest.now + 14.0) / 3.0).ceil() * 3.0;
    let end0 = rel0 + f64::from(quiet.duration);
    let rel1 = (((rel0 + f64::from(fw.min_sample_cycles)).max(end0 + 52.0) + 14.0) / 3.0).ceil() * 3.0;
    let (mut worst_peak, mut worst_pair) = (i32::MAX, i32::MAX);
    for center in [0.5 * (end0 + rel1), 0.5 * (rel0 + end0)] {
        let mut lit = crest.clone();
        let p_on = center - c.width * 0.5;
        lit.pulses = vec![ScaledPulse { on: p_on, off: p_on + c.width, peak_ua: c.signal * (1.0 - c.battery_droop) }];
        lit.cursor = 0;
        let o0 = lit.fast_measure_silicon(cal.floating_blocks, fw.min_sample_cycles, fw.measurement_blocks);
        let o1 = lit.fast_measure_silicon(cal.floating_blocks, fw.min_sample_cycles, fw.measurement_blocks);
        let q_nd = i32::from(quiet.normalized_duration());
        let d0 = q_nd - i32::from(o0.normalized_duration()) - i32::from(quiet.sample_gap_cycles);
        let d1 = q_nd - i32::from(o1.normalized_duration()) - i32::from(quiet.sample_gap_cycles);
        worst_peak = worst_peak.min(d0.max(d1));
        worst_pair = worst_pair.min(d0.max(0) + d1.max(0));
    }
    if worst_peak < 3 && worst_pair < 4 { return 2; }

    let mut noisy = c.clone();
    if c.flicker_pp_ua > 0.0 { noisy.ambient += 0.5 * c.flicker_pp_ua; noisy.flicker_pp_ua = 0.0; }
    noisy.now = 1_000_000.0; noisy.seed = 0x1234_5678; noisy.gauss_spare = None;
    noisy.tx_end_cycle = if noisy.post_tx_pfm_v > 0.0 { 1_000_000.0 - 240_000.0 } else { 0.0 };
    let mut spans = [0u32; 32];
    for slot in &mut spans {
        let (mut lo, mut hi) = (u16::MAX, 0u16);
        for _ in 0..64 {
            let o = noisy.fast_measure_silicon(cal.floating_blocks, fw.min_sample_cycles, fw.measurement_blocks);
            let nd = o.normalized_duration();
            lo = lo.min(nd); hi = hi.max(nd);
        }
        *slot = u32::from(hi.saturating_sub(lo));
    }
    spans.sort_unstable();
    let noise_pp = spans[24];
    let correlated = c.pwm_ua > 0.0 || c.cfl_pp_ua > 0.0 || matches!(c.holdout, HoldoutInterferer::TriacDimmer { .. });
    if noise_pp > MAX_QUIET_VARIATION
        || (f64::from(worst_peak) <= 1.35 * f64::from(noise_pp) + 3.0
            && (f64::from(worst_pair) <= 1.75 * f64::from(noise_pp) + 4.0 || correlated))
    {
        return 2;
    }
    0
}

pub fn drain_batch(
    dec: &mut Decoder,
    batch: &[InfraredObservation],
    live_cal: &mut InfraredCalibration,
    pending_reconfig: &mut bool,
    pending_blocks: &mut u32,
    mut on_byte: impl FnMut(&Decoder, InfraredDecodedByte),
) {
    let mut pos = 0usize;
    while pos < batch.len() {
        let (consumed, got) = dec.consume(&batch[pos..]);
        if consumed == 0 && got.is_none() { break; }
        for obs in &batch[pos..pos + consumed] {
            if (obs.flags & INFRARED_OBSERVATION_RECONFIGURE) != 0 {
                dec.set_window(live_cal.floating_blocks);
                live_cal.ready = true;
                live_cal.dark_streak = 0; live_cal.dark_longest = 0;
                live_cal.bright_streak = 0; live_cal.bright_longest = 0;
                live_cal.deadzone_streak = 0;
            }
        }
        let acq_gap = got.is_some_and(|b| (b.errors & INFRARED_ERROR_ACQUISITION_GAP) != 0);
        if live_cal.ready && (got.is_none() || acq_gap) {
            let idle = dec.is_idle();
            for obs in &batch[pos..pos + consumed] {
                let act = unsafe {
                    ir_cal_adapt(
                        live_cal, u32::from(obs.duration), u32::from(obs.floating_cycles),
                        (obs.flags & INFRARED_ERROR_ACQUISITION_GAP) != 0, idle,
                    )
                };
                if act != 0 {
                    live_cal.ready = false;
                    if act == 1 { *pending_reconfig = true; *pending_blocks = live_cal.floating_blocks; }
                    break;
                }
            }
        }
        pos += consumed;
        if let Some(b) = got { on_byte(dec, b); }
    }
}

pub fn calibrate_channel(c: &mut SiliconChannel, fw: FwConsts) -> (InfraredCalibration, Vec<InfraredObservation>) {
    let cal_deadline = c.now + f64::from(fw.cal_timeout_us) * 240.0;
    let mut cal = InfraredCalibration::new(fw.initial_float_blocks);
    for _ in 0..128 {
        if cal.ready || c.now >= cal_deadline { break; }
        let (mut longest, mut deadzone) = (0u32, true);
        for _ in 0..fw.capture_batch {
            let o = c.fast_measure_silicon(cal.floating_blocks, fw.min_sample_cycles, fw.measurement_blocks);
            longest = longest.max(u32::from(o.duration));
            if o.floating_cycles == 0 || o.duration > o.floating_cycles + 10 { deadzone = false; }
        }
        unsafe { ir_cal_observe(&mut cal, longest, deadzone) };
    }
    cal.ready = true;
    if cal.floating_blocks > 0 {
        for k in 0..16 {
            let o = c.fast_measure_silicon(0, fw.min_sample_cycles, fw.measurement_blocks);
            cal.probe_dur[k] = o.duration;
            cal.probe_flt[k] = o.floating_cycles;
        }
        unsafe { ir_cal_finish_probe(&mut cal) };
    }
    let mut startup = Vec::with_capacity(fw.cal_samples);
    while startup.len() < fw.cal_samples && c.now < cal_deadline {
        startup.push(c.fast_measure_silicon(cal.floating_blocks, fw.min_sample_cycles, fw.measurement_blocks));
    }
    (cal, startup)
}

pub fn init_decoder_from_startup(cal: &InfraredCalibration, startup: &[InfraredObservation]) -> Decoder {
    let mut dec = Decoder::new();
    dec.set_pad_probe(cal.floating_blocks, cal.probe_median_dur, cal.probe_median_flt);
    dec.measure_noise(startup);
    let mut pos = startup.len().saturating_sub(256);
    while pos < startup.len() {
        let (n, got) = dec.consume(&startup[pos..]);
        if n == 0 && got.is_none() { break; }
        pos += n;
    }
    dec.rearm();
    dec
}

#[allow(clippy::too_many_arguments)]
fn step_idle_until(
    c: &mut SiliconChannel, end: f64, fw: FwConsts, dec: &mut Decoder,
    live_cal: &mut InfraredCalibration, cpu1_blocks: &mut u32,
    pending_reconfig: &mut bool, pending_blocks: &mut u32, reconfigures: &mut u32,
    batch: &mut [InfraredObservation],
) {
    while c.now < end {
        let mut bflag = 0u8;
        if *pending_reconfig {
            *cpu1_blocks = *pending_blocks;
            bflag = INFRARED_OBSERVATION_RECONFIGURE;
            *pending_reconfig = false;
            *reconfigures += 1;
        }
        for slot in batch.iter_mut() {
            *slot = c.fast_measure_silicon(*cpu1_blocks, fw.min_sample_cycles, fw.measurement_blocks);
        }
        batch[0].flags |= bflag;
        drain_batch(dec, batch, live_cal, pending_reconfig, pending_blocks, |_, _| {});
    }
}

thread_local! {
    /// The Tier 1 job a thread is running, naming its IR_DUMP file.
    static DUMP_JOB: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };
}

pub fn run_silicon_full(
    mut c: SiliconChannel,
    payload_len: usize,
    fw: FwConsts,
    enclosure_out: Option<&Mutex<EnclosureStats>>,
) -> RunOutcome {
    let bytes = fill_payload(payload_len, c.payload_mode, c.seed);
    c.now = if c.wrap_ccount { f64::from(u32::MAX) - 3_000_000.0 } else { 10_000.0 };
    c.burst_seed = c.seed ^ 0x51a3_9c7d;
    c.last_v = c.pad.vdd_v;
    c.ar1_noise = 0.0; c.gauss_spare = None; c.pink_octaves = [0.0; 6]; c.pink_step = 0;
    c.poisson_next_cycle = 0.0; c.poisson_spike_until = 0.0;
    c.tx_end_cycle = 0.0; c.tv_burst_start = 0.0; c.cal_phase = true; c.lull_phase = false;
    c.pulses.clear(); c.cursor = 0; c.traffic_start = 1e18; c.recharge_unfenced = fw.recharge_unfenced;
    // An ambient shift starts where the case sets it below, never during calibration.
    c.shift_start = f64::INFINITY;

    if c.startup_probe {
        let start_t = c.now + 400_000.0;
        emit_bytes(&mut c, &[0x56], start_t, 0.0);
    }
    let (cal, startup) = calibrate_channel(&mut c, fw);
    if startup.is_empty() {
        return RunOutcome { errors: payload_len as u32, wrong_silent: 0, reconfigures: 0 };
    }

    let mut local_enc = EnclosureStats::new();
    if enclosure_out.is_some() && !c.startup_probe && startup.len() >= 64 {
        let (mut fmin, mut fmax) = (u16::MAX, 0u16);
        for o in &startup {
            if o.floating_cycles != 0 { fmin = fmin.min(o.floating_cycles); fmax = fmax.max(o.floating_cycles); }
            local_enc.bus_gap_max = local_enc.bus_gap_max.max(u32::from(o.sample_gap_cycles));
        }
        if fmax > fmin { local_enc.bus_flt_spread = local_enc.bus_flt_spread.max(u32::from(fmax - fmin)); }
        for w in startup.as_chunks::<64>().0 {
            let hi = w.iter().map(|o| o.normalized_duration().saturating_sub(u16::from(o.sample_gap_cycles))).max().unwrap_or(0);
            let lo = w.iter().map(|o| o.normalized_duration()).min().unwrap_or(0);
            local_enc.quiet_span_max = local_enc.quiet_span_max.max(u32::from(hi.saturating_sub(lo)));
        }
    }

    let mut dec = init_decoder_from_startup(&cal, &startup);
    c.ramp_start = c.now;
    let mut live_cal = InfraredCalibration::new(cal.floating_blocks);
    live_cal.ready = true;
    let (mut cpu1_blocks, mut pending_reconfig, mut pending_rearm) = (cal.floating_blocks, false, false);
    let (mut pending_blocks, mut reconfigures) = (cpu1_blocks, 0u32);
    c.cal_phase = false; c.pulses.clear(); c.cursor = 0;
    let mut batch = vec![InfraredObservation::default(); fw.capture_batch];

    if c.lull_ms > 0.0 {
        c.lull_phase = true;
        let end = c.now + c.lull_ms * 240_000.0;
        step_idle_until(&mut c, end, fw, &mut dec, &mut live_cal, &mut cpu1_blocks,
            &mut pending_reconfig, &mut pending_blocks, &mut reconfigures, &mut batch);
        c.lull_phase = false;
    }

    if c.immediate_rearm_sample >= 0 {
        c.traffic_start = c.now + 30.0 + f64::from(c.immediate_rearm_sample) * 620.0;
    } else if c.self_tx_ua > 0.0 {
        if c.use_startup_ambient && c.ambient_grace_ms > 0.0 {
            let end = c.now + 240_000.0 * c.ambient_grace_ms;
            step_idle_until(&mut c, end, fw, &mut dec, &mut live_cal, &mut cpu1_blocks,
                &mut pending_reconfig, &mut pending_blocks, &mut reconfigures, &mut batch);
            if !live_cal.ready && live_cal.floating_blocks != cpu1_blocks {
                cpu1_blocks = live_cal.floating_blocks;
                pending_reconfig = true;
                pending_blocks = cpu1_blocks;
            }
            dec.rearm();
        }
        let tx_end = c.now - 12_000.0;
        c.tx_end_cycle = tx_end;
        for k in 0..20 {
            let on = tx_end - f64::from(20 - k) * 2083.0;
            c.pulses.push(ScaledPulse { on, off: on + 390.0, peak_ua: c.self_tx_ua });
        }
        pending_rearm = true;
        c.traffic_start = tx_end + c.self_tx_gap_us * 240.0;
    } else if c.tv_remote_ua > 0.0 {
        c.tv_burst_start = c.now + 240_000.0;
        c.traffic_start = c.tv_burst_start + 23_500.0 * 240.0 + f64::from(c.seed % 2083);
    } else if matches!(
        c.holdout,
        HoldoutInterferer::Remote56k25 { .. }
            | HoldoutInterferer::RemoteRc5 { .. }
            | HoldoutInterferer::RemoteSonySirc { .. }
    ) {
        let bs_val = c.now + 240_000.0;
        match &mut c.holdout {
            HoldoutInterferer::Remote56k25 { burst_start, .. }
            | HoldoutInterferer::RemoteRc5 { burst_start, .. }
            | HoldoutInterferer::RemoteSonySirc { burst_start, .. } => *burst_start = bs_val,
            _ => {}
        }
        c.traffic_start = bs_val + 26_000.0 * 240.0 + f64::from(c.seed % 2083);
    } else if c.faceid_ua > 0.0 && !c.check_no_false_only {
        c.traffic_start = c.now + 18.0 * 240_000.0 + f64::from(c.seed % 2083);
    } else {
        let grace = if c.use_startup_ambient && !c.mid_packet_step { c.ambient_grace_ms * 240_000.0 } else { 80_000.0 };
        c.traffic_start = c.now + grace + f64::from(c.seed % 2083);
        if (c.shift_cycles - 120_000.0).abs() < 1.0 {
            c.shift_start = c.now;
            c.traffic_start += 1_000_000.0;
        } else if c.shift_cycles > 0.0 {
            c.shift_start = c.traffic_start;
        }
        if c.post_tx_pfm_v > 0.0 { c.tx_end_cycle = c.traffic_start - 900.0 * 240.0; }
    }

    if !c.check_no_false_only || c.signal > 0.0 {
        let (ts, droop) = (c.traffic_start, c.battery_droop);
        emit_bytes(&mut c, &bytes, ts, droop);
    }

    let end = c.traffic_start + payload_len as f64 * (10.0 * c.bit + c.inter_byte_gap_us * 240.0) + 300_000.0;
    let (mut rx, mut errors, mut wrong, mut rec_good) = (0usize, 0u32, 0u32, 0u32);
    // With required_from_byte, each byte is placed by when it completed and
    // only the required ones count.
    let mut required_good = vec![false; payload_len];
    let (mut had_error, mut prev_sat, mut max_pkt_dip) = (false, false, 0u32);
    let bg_est = startup.last().unwrap().normalized_duration();
    let ts_u32 = (c.traffic_start.round() as i64) as u32;

    // IR_DUMP=file writes the traffic phase's pulses, observations, decoder state and bytes
    // (e2e/ir_replay.py replays it).
    // A path ending in '/' is a directory: one file per Tier 1 job, named by its index
    // (seeds can repeat across jobs).
    let mut dump = std::env::var("IR_DUMP").ok().map(|p| {
        let path = if p.ends_with('/') { format!("{p}{:06}.txt", DUMP_JOB.with(|job| job.get())) } else { p };
        std::io::BufWriter::new(std::fs::File::create(path).unwrap())
    });
    if let Some(log) = dump.as_mut() {
        use std::io::Write as _;
        for p in &c.pulses { let _ = writeln!(log, "P {} {} {}", p.on, p.off, p.peak_ua); }
        let _ = writeln!(log, "C blocks={} probe_dur={} probe_flt={}", cal.floating_blocks, cal.probe_median_dur, cal.probe_median_flt);
        for o in &startup { let _ = writeln!(log, "S {} {} {} {} {}", o.end_cycle, o.duration, o.floating_cycles, o.sample_gap_cycles, o.flags); }
        let _ = writeln!(log, "T {} {} {}", c.traffic_start, c.bit, payload_len);
        for b in &bytes { let _ = write!(log, "{b:02x}"); }
        let _ = writeln!(log);
        let _ = writeln!(log, "V {} {}", u8::from(c.check_no_false_only), c.min_recovery_rx);
        // The decoder as the traffic phase finds it, so e2e/ir_replay.py replays exactly.
        let hex: String = dec.state().iter().map(|b| format!("{b:02x}")).collect();
        let _ = writeln!(log, "I {hex}");
    }
    let remote_burst = c.tv_remote_ua > 0.0
        || matches!(c.holdout, HoldoutInterferer::RemoteRc5 { .. } | HoldoutInterferer::RemoteSonySirc { .. }
            | HoldoutInterferer::Remote56k25 { .. });
    while c.now < end {
        let mut bflag = 0u8;
        if pending_reconfig {
            cpu1_blocks = pending_blocks; bflag |= INFRARED_OBSERVATION_RECONFIGURE;
            pending_reconfig = false; reconfigures += 1;
        }
        if pending_rearm { bflag |= INFRARED_OBSERVATION_REARM; pending_rearm = false; }
        for slot in &mut batch {
            *slot = c.fast_measure_silicon(cpu1_blocks, fw.min_sample_cycles, fw.measurement_blocks);
            if enclosure_out.is_some() && c.now >= c.traffic_start {
                let nd = slot.normalized_duration();
                if prev_sat && slot.floating_cycles > 0 && bg_est > nd {
                    local_enc.recovery_depth_max = local_enc.recovery_depth_max.max(u32::from(bg_est - nd));
                }
                prev_sat = slot.floating_cycles == 0 && cpu1_blocks > 0;
                if bg_est > nd {
                    max_pkt_dip = max_pkt_dip.max(u32::from(bg_est - nd));
                }
            }
        }
        batch[0].flags |= bflag;
        if let Some(log) = dump.as_mut() {
            use std::io::Write as _;
            for o in &batch {
                let _ = writeln!(log, "O {} {} {} {} {} {}", o.end_cycle, o.duration, o.floating_cycles, o.sample_gap_cycles, o.flags, o.floating_blocks);
            }
        }
        drain_batch(&mut dec, &batch, &mut live_cal, &mut pending_reconfig, &mut pending_blocks, |_d, b| {
            if let Some(log) = dump.as_mut() {
                use std::io::Write as _;
                let _ = writeln!(log, "B {} {:02x} {}", b.completed_cycle, b.value, b.errors);
            }
            if (b.completed_cycle.wrapping_sub(ts_u32) as i32) < 0 {
                // A remote's burst before a packet makes bytes a peer's UART would make
                // too; the packet checksum discards them (suites::in_requirements).
                if b.errors == 0 && !(remote_burst && !c.check_no_false_only) { wrong += 1; errors += 1; }
                return;
            }
            if c.required_from_byte > 0 {
                let k = ((b.completed_cycle.wrapping_sub(ts_u32) as i32) as f64 / (10.0 * c.bit)).floor() as usize;
                if k >= c.required_from_byte && k < payload_len && b.errors == 0 {
                    if b.value == (bytes[k] ^ 0xaa) { required_good[k] = true; } else { wrong += 1; }
                }
                rx += 1;
            } else if c.min_recovery_rx > 0 {
                if b.errors == 0 { if b.value == (bytes[0] ^ 0xaa) { rec_good += 1; } else { wrong += 1; } }
                rx += 1;
            } else {
                if b.errors != 0 || rx >= payload_len || b.value != (bytes[rx] ^ 0xaa) { errors += 1; }
                if b.errors != 0 { had_error = true; }
                else if !had_error && (rx >= payload_len || b.value != (bytes[rx] ^ 0xaa)) { wrong += 1; }
                rx += 1;
            }
        });
        if let Some(log) = dump.as_mut() {
            use std::io::Write as _;
            if std::env::var_os("IR_DUMP_STATE").is_some() {
                let hex: String = dec.state().iter().map(|b| format!("{b:02x}")).collect();
                let _ = writeln!(log, "D {:016x} {hex}", dec.digest());
            } else {
                let _ = writeln!(log, "D {:016x}", dec.digest());
            }
        }
    }

    if let Some(enc_mu) = enclosure_out {
        if errors == 0 && rx == payload_len && max_pkt_dip >= 6 {
            local_enc.weak_dip_min = local_enc.weak_dip_min.min(max_pkt_dip);
        }
        enc_mu.lock().unwrap().merge(&local_enc);
    }
    let total_err = if c.check_no_false_only {
        wrong
    } else if c.required_from_byte > 0 {
        wrong + required_good[c.required_from_byte.min(payload_len)..].iter().filter(|&&g| !g).count() as u32
    } else if c.min_recovery_rx > 0 {
        wrong + c.min_recovery_rx.saturating_sub(rec_good)
    } else {
        errors + rx.abs_diff(payload_len) as u32
    };
    RunOutcome { errors: total_err, wrong_silent: wrong, reconfigures }
}

pub struct SweepJob {
    pub ch: SiliconChannel,
    pub payload_len: usize,
    pub check_cliff: bool,
    pub record_enclosure: bool,
    pub label: String,
    pub err: u32,
    pub wrong_silent: u32,
    pub cliff_kind: u32,
    pub reconfigures: u32,
}

impl SweepJob {
    pub fn new(label: impl Into<String>, ch: SiliconChannel, payload_len: usize) -> Self {
        Self {
            ch, payload_len, check_cliff: false, record_enclosure: false, label: label.into(),
            err: 0, wrong_silent: 0, cliff_kind: 0, reconfigures: 0,
        }
    }
}

/// Counts run_pool calls so IR_DUMP files from different pools never share a name.
static DUMP_POOL: AtomicUsize = AtomicUsize::new(0);

pub fn run_pool(jobs: &mut [SweepJob], fw: FwConsts, enclosure: Option<&Mutex<EnclosureStats>>) {
    let pool = DUMP_POOL.fetch_add(1, Ordering::Relaxed);
    type JobRes = (u32, u32, u32, u32);
    let n_threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4).min(jobs.len().max(1));
    let next = AtomicUsize::new(0);
    let results: Vec<Mutex<Option<JobRes>>> = (0..jobs.len()).map(|_| Mutex::new(None)).collect();
    std::thread::scope(|s| {
        for _ in 0..n_threads {
            let (jobs_ref, next_ref, res_ref): (&[SweepJob], _, _) = (jobs, &next, &results);
            s.spawn(move || loop {
                let idx = next_ref.fetch_add(1, Ordering::Relaxed);
                if idx >= jobs_ref.len() { break; }
                let j = &jobs_ref[idx];
                // IR_ONLY=text runs only the cases whose label contains it (debugging).
                if std::env::var("IR_ONLY").is_ok_and(|only| !only.split('|').any(|o| j.label.contains(o))) {
                    *res_ref[idx].lock().unwrap() = Some((0, 0, 0, 0));
                    continue;
                }
                let mut ch = j.ch.clone();
                if std::env::var_os("IR_DUMP").is_some() {
                    let job_id = pool * 10_000 + idx;
                    DUMP_JOB.with(|job| job.set(job_id));
                    println!("IR_DUMP {job_id:06} {}", j.label);
                }
                let mut cliff_kind = 0u32;
                if j.check_cliff {
                    cliff_kind = channel_beyond_physical_cliff(ch.clone(), fw);
                    if cliff_kind == 1 { ch.check_no_false_only = true; }
                    else if cliff_kind == 2 { ch.signal = 0.0; ch.check_no_false_only = true; }
                }
                let out = run_silicon_full(ch, j.payload_len, fw, j.record_enclosure.then_some(enclosure).flatten());
                *res_ref[idx].lock().unwrap() = Some((out.errors, out.wrong_silent, cliff_kind, out.reconfigures));
            });
        }
    });
    for (j, r) in jobs.iter_mut().zip(results) {
        let (err, silent, cliff, reconf) = r.into_inner().unwrap().unwrap();
        j.err = err; j.wrong_silent = silent; j.cliff_kind = cliff; j.reconfigures = reconf;
    }
}
