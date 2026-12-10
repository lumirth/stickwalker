//! Real StickS3 hardware capture replays, 384 causal residual bootstrap replays,
//! and hardware statistical distribution enclosure checks.

use crate::ffi::{Decoder, FwConsts};
use crate::runner::EnclosureStats;
use stickwalker_e2e::pad_physics::{InfraredObservation, INFRARED_ERROR_ACQUISITION_GAP};
use std::fs;
use std::path::Path;
use std::sync::atomic::{AtomicUsize, Ordering};

pub fn load_obs_file(path: &Path, header_bytes: usize, legacy_8b: bool) -> (Vec<u32>, Vec<InfraredObservation>) {
    let raw = fs::read(path).unwrap_or_else(|e| panic!("Failed reading {}: {e}", path.display()));
    assert!(raw.len() >= header_bytes, "Truncated header in {}", path.display());
    let hdr = raw[..header_bytes]
        .as_chunks::<4>()
        .0
        .iter()
        .map(|&c| u32::from_le_bytes(c))
        .collect();
    let stride = if legacy_8b { 8 } else { 12 };
    let out = raw[header_bytes..]
        .chunks_exact(stride)
        .map(|c| {
            let dur = u16::from_le_bytes([c[4], c[5]]);
            let (sig, flt) = if legacy_8b {
                (dur, 0)
            } else {
                (u16::from_le_bytes([c[8], c[9]]), u16::from_le_bytes([c[10], c[11]]))
            };
            // Historical StickS3 hardware fixture files on disk stored legacy
            // signal_duration = dur - flt + (floating_blocks * 18 - 1) * 2 at
            // bytes 8..10; derive floating_blocks per record rather than assuming 12.
            let fb = if flt != 0 {
                let nom_flt = i32::from(sig) + i32::from(flt) - i32::from(dur);
                (((nom_flt / 2) + 1 + 9) / 18).clamp(1, 20) as u16
            } else {
                0
            };
            InfraredObservation {
                end_cycle: u32::from_le_bytes([c[0], c[1], c[2], c[3]]),
                duration: dur,
                flags: c[6],
                sample_gap_cycles: c[7],
                floating_blocks: fb,
                floating_cycles: flt,
            }
        })
        .collect::<Vec<InfraredObservation>>();
    // A reading that crossed while floating stored signal_duration = dur and no
    // floating time, so it carries no window of its own; the sampler was in the
    // same window as the floating readings around it (firmware stamps every
    // record with its window). Read as window 0 it would pose as a direct-pulled
    // reading, charging the pull-down for its whole duration.
    let mut out = out;
    if !legacy_8b {
        let mut prev = out.iter().map(|o| o.floating_blocks).find(|&b| b != 0).unwrap_or(0);
        for o in &mut out {
            if o.floating_cycles != 0 { prev = o.floating_blocks; } else { o.floating_blocks = prev; }
        }
    }
    (hdr, out)
}

fn replay_state_capture(name: &str, path: &Path, quiet_prefix: usize, extra_noise_cyc: i32, expected: &[u8]) -> bool {
    let (_state, obs) = load_obs_file(path, 16, false);
    assert!(!obs.is_empty());
    // Pure black-box startup through the public API (set_pad_probe + measure_noise +
    // consume + rearm): either calibrate directly on the fixture's own real StickS3
    // quiet prefix (when present), or seed 256 quiet observations matching the StickS3
    // pad that recorded the capture (dur=560, flt=452, gap=3; direct probe dur=108, flt=0).
    let mut dec = Decoder::new();
    dec.set_pad_probe(12, 108, 0);
    let replay_obs: &[InfraredObservation] = if quiet_prefix >= 64 && quiet_prefix < obs.len() {
        let cal_slice = &obs[..quiet_prefix];
        dec.measure_noise(cal_slice);
        let mut qat = 0;
        while qat < cal_slice.len() {
            let (c, got) = dec.consume(&cal_slice[qat..]);
            if c == 0 && got.is_none() { break; }
            qat += c;
        }
        &obs[quiet_prefix..]
    } else {
        let mut quiet = Vec::with_capacity(256);
        for i in 0..256u32 {
            let jitter = if extra_noise_cyc > 0 {
                if (i & 1) == 0 { extra_noise_cyc } else { -extra_noise_cyc }
            } else {
                0
            };
            let dur = (560 + jitter) as u16;
            quiet.push(InfraredObservation {
                end_cycle: obs[0].end_cycle.wrapping_sub(626 * (256 - i)),
                duration: dur,
                flags: 0,
                sample_gap_cycles: 3,
                floating_blocks: 12,
                floating_cycles: 452,
            });
        }
        dec.measure_noise(&quiet);
        let mut qat = 0;
        while qat < quiet.len() {
            let (c, got) = dec.consume(&quiet[qat..]);
            if c == 0 && got.is_none() { break; }
            qat += c;
        }
        &obs[..]
    };
    dec.rearm();
    let (mut at, mut decoded, mut damaged) = (0, 0, 0);
    while at < replay_obs.len() {
        let (c, got) = dec.consume(&replay_obs[at..]);
        if let Some(b) = got {
            if b.errors != 0 || decoded >= expected.len() || b.value != expected[decoded] { damaged += 1; }
            decoded += 1;
        }
        if c == 0 && got.is_none() { break; }
        at += c;
    }
    println!("  {name}: {decoded} of {} bytes, {damaged} errors", expected.len());
    decoded != expected.len() || damaged != 0
}

/// The peer capture holds seven header bytes: the seventh's stop slot ends 1749
/// cycles before the capture does, dark, and its pulses match the other six in
/// amplitude. Its first list stopped at six because the decoder of the day
/// decided a byte only from readings past its stop.
const PEER_PACKET: &[u8] = &[0xfa, 0x02, 0xf0, 0x91, 0xf3, 0xc0, 0xa4];

pub fn run_hardware_captures(fixtures_dir: &Path, fw: FwConsts) -> usize {
    println!("=== 1. Real StickS3 Hardware Captures (7 fixtures) ===");
    let (_, timed_quiet_obs) = load_obs_file(&fixtures_dir.join("gpio5-timed-quiet.bin"), 0, false);
    let mut total_failed = 0usize;
    for (fname, legacy, fixture_idx) in [
        ("gpio5-quiet.bin", true, 0usize),
        ("gpio5-timed-quiet.bin", false, 1),
        ("gpio5-timed-bus-load.bin", false, 2),
        ("gpio5-post-transfer-quiet.bin", false, 3),
    ] {
        let (_, obs) = load_obs_file(&fixtures_dir.join(fname), 0, legacy);
        assert_eq!(obs.len(), 8192);
        let (mut failed, mut windows, mut false_bytes, mut errors) = (0, 0, 0, 0);
        // The window before 0 calibrates from something other than the
        // fixture's own readings: a perturbed copy (the legacy capture) or
        // another session's quiet line (post-transfer). The firmware never
        // decodes uncalibrated (measure_receiver_noise runs first), so the
        // other fixtures start at their own first window.
        let mut start: isize = if legacy || fixture_idx == 3 { -64 } else { 0 };
        while start + fw.cal_samples as isize <= 8192 {
            let mut dec = Decoder::new();
            if legacy && start < 0 {
                let mut cal = obs.clone();
                // Mutate `duration` (which firmware reads), not unread `signal_duration`.
                for s in &mut cal[1024..1032] {
                    s.duration = s.duration.saturating_sub(100);
                }
                dec.measure_noise(&cal[..fw.cal_samples]);
            }
            if fixture_idx == 3 && start < 0 { dec.measure_noise(&timed_quiet_obs[..fw.cal_samples]); }
            if start >= 0 { dec.measure_noise(&obs[start as usize..start as usize + fw.cal_samples]); }
            let (mut at, mut bytes, mut damaged) = (0, 0, 0);
            while at < obs.len() {
                let (c, got) = dec.consume(&obs[at..]);
                if let Some(b) = got { if b.errors != 0 { damaged += 1; } else { bytes += 1; } }
                if c == 0 && got.is_none() { break; }
                at += c;
            }
            windows += 1;
            if bytes != 0 || damaged != 0 { failed += 1; }
            false_bytes += bytes;
            errors += damaged;
            start += 64;
        }
        println!("  {fname}: {windows} cases, {failed} failed, {false_bytes} false bytes, {errors} errors");
        total_failed += failed;
    }

    // Split-pulse HGSS capture (black-box public API startup on direct-pulled dur=356 baseline).
    let (_, split_obs) = load_obs_file(&fixtures_dir.join("gpio5-split-pulse.bin"), 0, true);
    let mut dec = Decoder::new();
    dec.set_pad_probe(0, 356, 0);
    let split_quiet: Vec<InfraredObservation> = (0..256u32)
        .map(|i| {
            let dur = if (i & 1) == 0 { 357 } else { 355 };
            InfraredObservation {
                end_cycle: split_obs[0].end_cycle.wrapping_sub(400 * (256 - i)),
                duration: dur,
                flags: 0,
                sample_gap_cycles: 2,
                floating_blocks: 0,
                floating_cycles: 0,
            }
        })
        .collect();
    dec.measure_noise(&split_quiet);
    let mut qat = 0;
    while qat < split_quiet.len() {
        let (c, got) = dec.consume(&split_quiet[qat..]);
        if c == 0 && got.is_none() { break; }
        qat += c;
    }
    dec.rearm();
    let expected = [0x67u8, 0x59u8];
    let (mut at, mut decoded, mut damaged) = (0, 0, 0);
    while at < split_obs.len() {
        let (c, got) = dec.consume(&split_obs[at..]);
        if let Some(b) = got {
            if b.errors != 0 || decoded >= expected.len() || b.value != expected[decoded] { damaged += 1; }
            decoded += 1;
        }
        if c == 0 && got.is_none() { break; }
        at += c;
    }
    println!("  Split-pulse capture: {decoded} of 2 bytes, {damaged} errors");
    if decoded != 2 || damaged != 0 { total_failed += 1; }

    total_failed += usize::from(replay_state_capture(
        "Close-range DS capture", &fixtures_dir.join("gpio5-ds-close-range.bin"), 192, 0, &[0xfa, 0x01],
    ));
    total_failed += usize::from(replay_state_capture(
        "Weak Stick-to-Stick capture (nominal baseline)",
        &fixtures_dir.join("gpio5-stick-peer.bin"), 0, 0, PEER_PACKET,
    ));
    total_failed += usize::from(replay_state_capture(
        "Weak Stick-to-Stick capture (noisy +/-2 cyc baseline)",
        &fixtures_dir.join("gpio5-stick-peer.bin"), 0, 2, PEER_PACKET,
    ));
    total_failed
}

/// Returns `(tier1_contract_fails, tier2_telemetry_fails)`.
/// Tier 1 covers real unamplified 1.0x hardware noise at comfortable signal levels
/// (10 uA & 28.5 uA) across both same-capture and cross-capture (timed-quiet -> post-transfer).
/// Tier 2 covers borderline weak (7 uA) and 1.25x amplified-noise replays as telemetry only.
pub fn run_causal_bootstrap(fixtures_dir: &Path) -> (usize, usize) {
    let (_, cal_obs) = load_obs_file(&fixtures_dir.join("gpio5-timed-quiet.bin"), 0, false);
    let (_, bus_obs) = load_obs_file(&fixtures_dir.join("gpio5-timed-bus-load.bin"), 0, false);
    let (_, post_obs) = load_obs_file(&fixtures_dir.join("gpio5-post-transfer-quiet.bin"), 0, false);
    let specs: [(&str, &[InfraredObservation], f64, f64, bool); 8] = [
        // Tier 1 Contract (1.0x real hardware noise, 10 uA & 28.5 uA)
        ("timed-bus-load", &bus_obs, 10.0, 1.0, true),
        ("timed-bus-load", &bus_obs, 28.5, 1.0, true),
        ("post-transfer-quiet", &post_obs, 10.0, 1.0, true),
        ("post-transfer-quiet", &post_obs, 28.5, 1.0, true),
        // Tier 2 Telemetry (borderline 7 uA & 1.25x amplified noise)
        ("timed-bus-load", &bus_obs, 7.0, 1.0, false),
        ("timed-bus-load", &bus_obs, 10.0, 1.25, false),
        ("post-transfer-quiet", &post_obs, 7.0, 1.0, false),
        ("post-transfer-quiet", &post_obs, 28.5, 1.25, false),
    ];
    let t1_fail = AtomicUsize::new(0);
    let t2_fail = AtomicUsize::new(0);
    std::thread::scope(|s| {
        for &(name, raw_obs, sig_ua, noise_scale, is_tier1) in &specs {
            let (cal_ref, t1, t2) = (&cal_obs, &t1_fail, &t2_fail);
            s.spawn(move || {
                let mut scaled = raw_obs.to_vec();
                if noise_scale > 1.0 {
                    let mean = raw_obs.iter().map(|o| f64::from(o.normalized_duration())).sum::<f64>() / raw_obs.len() as f64;
                    for (dst, src) in scaled.iter_mut().zip(raw_obs.iter()) {
                        let nd0 = src.normalized_duration();
                        let adj = ((f64::from(nd0) - mean) * (noise_scale - 1.0)).round() as i32;
                        let (ns, nd) = (i32::from(nd0) + adj, i32::from(src.duration) + adj);
                        if ns > 80 && nd > 80 && ns < 1400 && nd < 1400 {
                            dst.duration = nd as u16;
                        }
                    }
                }
                let (mut failures, mut mod_obs) = (0usize, Vec::with_capacity(8192));
                for trial in 0..32u32 {
                    for mode in 0..2u32 {
                        let mut dec = Decoder::new();
                        let cal_src = if mode == 0 { &scaled[..4096] } else { &cal_ref[..4096] };
                        dec.measure_noise(cal_src);
                        let mut at = 0;
                        while at < 4096 {
                            let (c, got) = dec.consume(&cal_src[at..]);
                            if c == 0 && got.is_none() { break; }
                            at += c;
                        }
                        dec.rearm();
                        let mut cur_rel = f64::from(cal_src[4095].end_cycle) + 10_000.0;
                        let t0 = cur_rel + 150.0 * 635.0 + f64::from((trial * 173) % 2083);
                        let msg: [u8; 24] = std::array::from_fn(|i| (i as u32 * 53 + trial) as u8);
                        let mut pulses = Vec::with_capacity(240);
                        for (i, &byte) in msg.iter().enumerate() {
                            let serial = 0x200u32 | (u32::from(byte) << 1);
                            for bit in 0..10u32 {
                                if (serial & (1u32 << bit)) == 0 {
                                    let on = t0 + ((i * 10 + bit as usize) as f64) * 2083.333;
                                    pulses.push((on, on + 390.0));
                                }
                            }
                        }
                        let mut pcur = 0usize;
                        mod_obs.clear();
                        for k in (150 + trial as usize * 120)..8191 {
                            let next_rel = raw_obs[k + 1].end_cycle.wrapping_sub(u32::from(raw_obs[k + 1].duration));
                            let mut overhead = next_rel.wrapping_sub(raw_obs[k].end_cycle);
                            if overhead > 500 { overhead = 72; }
                            let (r, e) = (cur_rel, cur_rel + f64::from(scaled[k].duration) - 4.0);
                            while pcur < pulses.len() && pulses[pcur].1 <= r { pcur += 1; }
                            let mut shorten = 0.0;
                            let mut p = pcur;
                            while p < pulses.len() && pulses[p].0 < e {
                                let ov = e.min(pulses[p].1) - r.max(pulses[p].0);
                                if ov > 0.0 { shorten += sig_ua * ov * 0.02905; }
                                p += 1;
                            }
                            let sh = shorten.round() as i32;
                            let new_dur = (i32::from(scaled[k].duration) - sh).clamp(58, 65535);
                            let (mut new_flt, mut new_gap) = (scaled[k].floating_cycles, scaled[k].sample_gap_cycles);
                            if new_flt != 0 && new_dur < i32::from(new_flt) {
                                new_flt = 0; new_gap = 17;
                            }
                            let new_end = r + f64::from(new_dur);
                            mod_obs.push(InfraredObservation {
                                end_cycle: (new_end.round() as i64) as u32,
                                duration: new_dur as u16, flags: scaled[k].flags,
                                sample_gap_cycles: new_gap, floating_blocks: scaled[k].floating_blocks, floating_cycles: new_flt,
                            });
                            cur_rel = (r + 224.0).max(new_end + f64::from(overhead));
                        }
                        let (mut rx, mut err, mut at) = (0usize, 0usize, 0usize);
                        while at < mod_obs.len() {
                            let (c, got) = dec.consume(&mod_obs[at..]);
                            if let Some(b) = got {
                                if (b.completed_cycle.wrapping_sub(t0 as u32) as i32) > 0 {
                                    if b.errors != 0 || rx >= msg.len() || b.value != (msg[rx] ^ 0xaa) { err += 1; }
                                    rx += 1;
                                }
                            }
                            if c == 0 && got.is_none() { break; }
                            at += c;
                        }
                        // BOOT_DUMP=DIR keeps trial 0's cases and every failing one,
                        // in FAR_DUMP's format (no pad probe: header window and
                        // probe are zero).
                        let failed = rx != msg.len() || err != 0;
                        if trial == 0 || failed {
                            if let Ok(dir) = std::env::var("BOOT_DUMP") {
                                use std::io::Write;
                                let path = format!("{dir}/{name}-{sig_ua}-{noise_scale}-{mode}-t{trial}.far");
                                let mut f = std::io::BufWriter::new(std::fs::File::create(&path).unwrap());
                                for v in [0u32, 0, 0, 4096] { f.write_all(&v.to_le_bytes()).unwrap(); }
                                for o in cal_src.iter().chain(mod_obs.iter()) {
                                    f.write_all(&o.end_cycle.to_le_bytes()).unwrap();
                                    f.write_all(&o.duration.to_le_bytes()).unwrap();
                                    f.write_all(&[o.flags, o.sample_gap_cycles]).unwrap();
                                    f.write_all(&o.floating_blocks.to_le_bytes()).unwrap();
                                    f.write_all(&o.floating_cycles.to_le_bytes()).unwrap();
                                }
                                println!("BOOT_DUMP {path} failed={failed} t0={} msg^aa={:02x?}", t0 as u32, msg.iter().map(|b| b ^ 0xaa).collect::<Vec<u8>>());
                            }
                        }
                        if rx != msg.len() || err != 0 { failures += 1; }
                    }
                }
                if failures != 0 {
                    let tag = if is_tier1 { "TIER1 FAIL" } else { "TELEMETRY" };
                    println!("  {tag} bootstrap {name} sig={sig_ua:.1}uA scale={noise_scale:.2}x: {failures}/64 failed");
                }
                if is_tier1 {
                    t1.fetch_add(failures, Ordering::Relaxed);
                } else {
                    t2.fetch_add(failures, Ordering::Relaxed);
                }
            });
        }
    });
    let (f1, f2) = (t1_fail.load(Ordering::Relaxed), t2_fail.load(Ordering::Relaxed));
    println!(
        "=== 2. Causal Silicon Residual Bootstrap: Tier1 (1.0x @ 10/28.5uA)={f1}/256 | Tier2 (7uA / 1.25x)={f2}/256 ==="
    );
    (f1, f2)
}

pub fn check_hardware_enclosure(fixtures_dir: &Path, sim: &EnclosureStats) -> usize {
    fn max_quiet_span(obs: &[InfraredObservation]) -> u32 {
        let valid: Vec<_> = obs.iter().filter(|o| (o.flags & INFRARED_ERROR_ACQUISITION_GAP) == 0).collect();
        valid.as_chunks::<64>().0.iter().map(|w| {
            let hi = w.iter().map(|o| o.normalized_duration().saturating_sub(u16::from(o.sample_gap_cycles))).max().unwrap_or(0);
            let lo = w.iter().map(|o| o.normalized_duration()).min().unwrap_or(0);
            u32::from(hi.saturating_sub(lo))
        }).max().unwrap_or(0)
    }
    let (_, q1) = load_obs_file(&fixtures_dir.join("gpio5-timed-quiet.bin"), 0, false);
    let (_, q2) = load_obs_file(&fixtures_dir.join("gpio5-timed-bus-load.bin"), 0, false);
    let (_, q3) = load_obs_file(&fixtures_dir.join("gpio5-post-transfer-quiet.bin"), 0, false);
    let (_, q4) = load_obs_file(&fixtures_dir.join("gpio5-quiet.bin"), 0, true);
    let hw_quiet = [q1, q2.clone(), q3, q4].iter().map(|v| max_quiet_span(v)).max().unwrap_or(0);
    let bus_flts: Vec<u16> = q2.iter().filter(|o| (o.flags & 4) == 0 && o.floating_cycles > 0).map(|o| o.floating_cycles).collect();
    let hw_flt = u32::from(bus_flts.iter().copied().max().unwrap_or(0) - bus_flts.iter().copied().min().unwrap_or(0));
    let hw_gap = q2.iter().filter(|o| (o.flags & 4) == 0).map(|o| u32::from(o.sample_gap_cycles)).max().unwrap_or(0);

    let (_, ds) = load_obs_file(&fixtures_dir.join("gpio5-ds-close-range.bin"), 16, false);
    let mut ds_sigs: Vec<u16> = ds.iter().map(|o| o.normalized_duration()).collect();
    ds_sigs.sort_unstable();
    let ds_bg = ds_sigs[ds_sigs.len() / 2];
    let hw_rec = ds.windows(2).filter(|w| w[0].floating_cycles == 0 && w[1].floating_cycles > 0)
        .map(|w| u32::from(ds_bg.saturating_sub(w[1].normalized_duration()))).max().unwrap_or(0);

    let (_, peer) = load_obs_file(&fixtures_dir.join("gpio5-stick-peer.bin"), 16, false);
    let mut peer_sigs: Vec<u16> = peer.iter().map(|o| o.normalized_duration()).collect();
    peer_sigs.sort_unstable();
    let peer_bg = peer_sigs[peer_sigs.len() / 2];
    let hw_weak = peer.iter().map(|o| u32::from(peer_bg.saturating_sub(o.normalized_duration()))).max().unwrap_or(0);

    let checks = [
        (sim.quiet_span_max >= hw_quiet, format!("quiet_span sim={} < hw={hw_quiet}", sim.quiet_span_max)),
        (sim.bus_flt_spread >= hw_flt, format!("flt_spread sim={} < hw={hw_flt}", sim.bus_flt_spread)),
        (sim.bus_gap_max >= hw_gap, format!("gap_max sim={} < hw={hw_gap}", sim.bus_gap_max)),
        (sim.recovery_depth_max >= hw_rec, format!("rec_depth sim={} < hw={hw_rec}", sim.recovery_depth_max)),
        (sim.weak_dip_min <= hw_weak, format!("weak_dip sim={} > hw={hw_weak}", sim.weak_dip_min)),
    ];
    let mut fails = 0;
    for (ok, msg) in checks {
        if !ok { println!("  ENCLOSURE FAIL: {msg}"); fails += 1; }
    }
    if fails == 0 {
        println!(
            "  Hardware statistical enclosure: PASS (quiet_span sim={}>=hw={hw_quiet}, flt_spread sim={}>=hw={hw_flt}, gap sim={}>=hw={hw_gap}, recovery sim={}>=hw={hw_rec}, weak_dip sim={}<={hw_weak}hw)",
            sim.quiet_span_max, sim.bus_flt_spread, sim.bus_gap_max, sim.recovery_depth_max, sim.weak_dip_min
        );
    }
    fails
}
