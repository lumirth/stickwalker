mod captures;
mod ffi;
mod runner;
mod suites;

use ffi::{Decoder, FwConsts};
use stickwalker_e2e::pad_physics::SiliconChannel;
use std::env;
use std::path::PathBuf;
use std::time::Instant;

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.iter().any(|a| a == "--help" || a == "-h") {
        print!("usage: ir_verify [--quick] [--stream N] [--sweeps-only] [--lockstep-only] [--no-far] [--strict]\n\n\
                Exits 1 when a requirement (docs/infrared-requirements.md) fails, 2 when a binary is stale.\n\n\
                Environment:\n{}", stickwalker_e2e::knobs::help(stickwalker_e2e::knobs::IR_VERIFY));
        return;
    }
    let quick = args.iter().any(|a| a == "--quick");
    let strict = args.iter().any(|a| a == "--strict");
    let lockstep_only = args.iter().any(|a| a == "--lockstep-only");
    let sweeps_only = args.iter().any(|a| a == "--sweeps-only");
    let skip_far = args.iter().any(|a| a == "--no-far");
    let extra_seeds: usize = args.windows(2).find(|w| w[0] == "--extra-seeds").and_then(|w| w[1].parse().ok()).unwrap_or(0);
    let adc_err_mv: f64 = args.windows(2).find(|w| w[0] == "--adc-err-mv").and_then(|w| w[1].parse().ok()).unwrap_or(50.0);
    // Firmware diode.c uses ADC_ATTEN_DB_6 (~1750 mV full-scale clip), not DB_12 (3100 mV).
    let adc_clip_mv: f64 = args.windows(2).find(|w| w[0] == "--adc-clip-mv").and_then(|w| w[1].parse().ok()).unwrap_or(1750.0);
    // An independent noise and stall realization for every channel.
    let stream: u32 = args.windows(2).find(|w| w[0] == "--stream").and_then(|w| w[1].parse().ok()).unwrap_or(0);
    stickwalker_e2e::pad_physics::NOISE_STREAM.store(stream, std::sync::atomic::Ordering::Relaxed);
    if let Some(w) = stickwalker_e2e::knobs::var("IR_MERGE_WINDOW").ok().and_then(|v| v.parse().ok()) {
        stickwalker_e2e::pad_physics::MERGE_WINDOW.store(w, std::sync::atomic::Ordering::Relaxed);
    }

    let root = PathBuf::from(env!("CARGO_MANIFEST_DIR")).parent().unwrap().to_path_buf();
    let fixtures_dir = root.join("e2e/fixtures");
    let rom_path = root.join(".deps/idf-tools/tools/esp-rom-elfs/20241011/esp32s3_rev0_rom.elf");
    let fw_dir = root.join("build/firmware");
    let fw = FwConsts::load();
    let t0 = Instant::now();
    // A stale ir_verify measures an older decoder; stale firmware prices
    // another decoder's CPU (e2e/src/freshness.rs).
    if let Ok(exe) = std::env::current_exe() {
        if let Err(why) = stickwalker_e2e::freshness::check(&root, &exe, "ir_verify") {
            eprintln!("ir_verify: {why}");
            std::process::exit(2);
        }
    }
    let firmware = || {
        let elf = fw_dir.join("stickwalker.elf");
        if !rom_path.is_file() || !elf.is_file() {
            return false;
        }
        if let Err(why) = stickwalker_e2e::freshness::check(&root, &elf, "firmware") {
            eprintln!("ir_verify: firmware {why}");
            std::process::exit(2);
        }
        true
    };

    if lockstep_only {
        if !firmware() {
            eprintln!("ir_verify: the lockstep needs the ROM and build/firmware/stickwalker.elf");
            std::process::exit(1);
        }
        if suites::run_assembly_lockstep(&rom_path, &fw_dir, fw) != 0 {
            std::process::exit(1);
        }
        return;
    }

    if sweeps_only {
        let base = SiliconChannel::default();
        let has_firmware = firmware();
        let m_fails = suites::run_mechanism_sweeps(&base, fw);
        let h_fails = if has_firmware {
            suites::run_cpu0_priced_daylight_headroom(&rom_path, &fw_dir)
        } else {
            0
        };
        let elapsed = t0.elapsed().as_secs_f64();
        println!("\nSWEEPS ({elapsed:.2}s): fails={} [mech={m_fails} headroom={h_fails}]", m_fails + h_fails);
        if m_fails + h_fails != 0 {
            std::process::exit(1);
        }
        return;
    }

    println!(
        "ir_verify: sizeof(InfraredDecoder)={} B, cal_samples={}, cal_timeout={} us, mode={}",
        Decoder::sizeof(), fw.cal_samples, fw.cal_timeout_us,
        if quick { "quick" } else { "full" }
    );

    let base = SiliconChannel::default();
    let joint_draws: usize = stickwalker_e2e::knobs::var("IR_JOINT_DRAWS").ok().and_then(|v| v.parse().ok())
        .unwrap_or(if quick { 300 } else { 2000 });
    // IR_JOINT_SEED draws another set: fixes traced against one set are no
    // evidence on it, so a verdict needs draws nobody tuned against.
    let joint_seed: u32 = stickwalker_e2e::knobs::var("IR_JOINT_SEED").ok()
        .and_then(|v| u32::from_str_radix(v.trim_start_matches("0x"), 16).ok())
        .unwrap_or(0x51ed_270b);
    let dumping = stickwalker_e2e::knobs::var_os("IR_DUMP").is_some() || stickwalker_e2e::knobs::var_os("FAR_DUMP").is_some();
    if let Err(why) = stickwalker_e2e::heldout::check_dump(&root, dumping, stream, joint_seed) {
        eprintln!("ir_verify: {why}");
        std::process::exit(2);
    }
    if stickwalker_e2e::knobs::var_os("JOINT_ONLY").is_some() {
        // The joint falsifier alone (IR_ONLY=text narrows it to matching draws).
        let fails = suites::run_joint_falsifier(&base, fw, joint_draws, joint_seed);
        std::process::exit(i32::from(fails != 0));
    }
    if stickwalker_e2e::knobs::var_os("IR_ONLY").is_some() {
        // Debugging one Tier 1 case: run only the fleet, where IR_ONLY selects it.
        let (fails, _, _) = suites::run_core_fleet_contract(&base, fw, &fixtures_dir, quick);
        std::process::exit(i32::from(fails != 0));
    }
    if stickwalker_e2e::knobs::var_os("FAR_ONLY").is_some() {
        // Debugging the quiet line: run only section 6b (FAR_DUMP=DIR keeps its readings).
        let (fails, _) = suites::run_quiet_far(&base, fw, if quick { 1.0 } else { 10.0 });
        std::process::exit(i32::from(fails != 0));
    }
    if stickwalker_e2e::knobs::var_os("HOST_ONLY").is_some() {
        // The host-side gates that run in seconds: real captures, bootstrap, the quiet line.
        let hw = captures::run_hardware_captures(&fixtures_dir, fw);
        let (b1, b2) = captures::run_causal_bootstrap(&fixtures_dir);
        let (far, far_outside) = suites::run_quiet_far(&base, fw, 10.0);
        println!("HOST ({:.1}s): hw={hw} boot1x={b1} boot_edge={b2} far={far} far_outside={far_outside}", t0.elapsed().as_secs_f64());
        std::process::exit(i32::from(hw + b1 + far != 0));
    }
    let has_firmware = firmware();
    let hw_fails = captures::run_hardware_captures(&fixtures_dir, fw);
    let (boot_t1_fails, boot_t2_fails) = captures::run_causal_bootstrap(&fixtures_dir);
    let struct_fails = suites::run_structural_invariants(&base, fw);
    let mech_fails = suites::run_mechanism_sweeps(&base, fw);
    let cliff_fails = suites::run_cliff_table(&base, fw, quick);
    let (fleet_t1_fails, enclosure_fails, edge_t2_fails) =
        suites::run_core_fleet_contract(&base, fw, &fixtures_dir, quick);

    let (mu, lam, g_gens, w_gens) = if quick { (12, 24, 4, 3) } else { (24, 48, 10, 8) };
    let mut falsifier_hits = 0usize;
    let mut falsifier_cliff_false = 0usize;
    for (si, (gseed, wseed)) in std::iter::once((0xdead_beef, 0xcafe_babe))
        .chain((0..extra_seeds).map(|i| {
            (
                0x1357_9bdfu32.wrapping_add(i as u32 * 0x9e37_79b9),
                0x2468_ace0u32.wrapping_add(i as u32 * 0x7f4a_7c15),
            )
        }))
        .enumerate()
    {
        let (gh, ge, gc, gcf) = suites::run_falsifier_mode("general", &base, false, mu, lam, g_gens, gseed, fw);
        let (wh, we, wc, wcf) = suites::run_falsifier_mode("weak", &base, true, mu, lam, w_gens, wseed, fw);
        println!(
            "=== 5. Dual Falsifier [seed#{si}] general={gh}/{ge} (cliff={gc}, silent_false={gcf}) | weak={wh}/{we} (cliff={wc}, silent_false={wcf}) ==="
        );
        falsifier_hits += gh + wh;
        falsifier_cliff_false += gcf + wcf;
    }

    let joint_fails = suites::run_joint_falsifier(&base, fw, joint_draws, joint_seed);
    let (holdout_fails, _) = suites::run_profile_b_holdout(&base, fw);
    let (far_fails, far_outside) = if skip_far { (0, 0) } else { suites::run_quiet_far(&base, fw, if quick { 1.0 } else { 10.0 }) };
    let diode_fails = suites::run_diode_monte_carlo(adc_err_mv, adc_clip_mv, fw);
    let lockstep_fails = if has_firmware {
        suites::run_assembly_lockstep(&rom_path, &fw_dir, fw)
            + suites::run_cpu0_priced_daylight_headroom(&rom_path, &fw_dir)
    } else {
        println!("=== 8. Assembly Lockstep: SKIP (ROM or build/firmware not present) ===");
        0
    };

    let elapsed = t0.elapsed().as_secs_f64();
    // Tier 1 gates with no failure budget; Tier 2 is telemetry and never gates.
    let tier1_fails = hw_fails + boot_t1_fails + struct_fails + mech_fails + cliff_fails + fleet_t1_fails
        + enclosure_fails + diode_fails + lockstep_fails + far_fails + joint_fails;
    let tier2_telemetry = boot_t2_fails + edge_t2_fails + falsifier_hits + holdout_fails + far_outside;

    for (k, v) in [("captures.fails", hw_fails), ("bootstrap.tier1_fails", boot_t1_fails), ("bootstrap.edge_fails", boot_t2_fails),
                   ("structural.fails", struct_fails), ("mechanism.fails", mech_fails), ("floors.fails", cliff_fails),
                   ("enclosure.fails", enclosure_fails), ("far.gated_false_bytes", far_fails), ("far.telemetry_false_bytes", far_outside),
                   ("diode.fails", diode_fails), ("lockstep_and_cpu.fails", lockstep_fails), ("holdout.fails", holdout_fails),
                   ("falsifier.hits", falsifier_hits), ("tier1.fails", tier1_fails)] {
        println!("REPORT {k}={v}");
    }
    println!(
        "\nTIER 1 CONTRACT ({elapsed:.2}s): fails={tier1_fails} [hw={hw_fails} boot1x={boot_t1_fails} struct={struct_fails} mech={mech_fails} cliff={cliff_fails} fleet={fleet_t1_fails} joint={joint_fails} enc={enclosure_fails} far={far_fails} diode={diode_fails} lockstep={lockstep_fails}]"
    );
    println!(
        "TIER 2 TELEMETRY (non-gating): total={tier2_telemetry} [boot_edge={boot_t2_fails} weak_edge={edge_t2_fails} falsifier={falsifier_hits}(cliff_false={falsifier_cliff_false}) holdout={holdout_fails} far_outside={far_outside}]"
    );
    if tier1_fails != 0 || (strict && tier2_telemetry != 0) {
        std::process::exit(1);
    }
}
