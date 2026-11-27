//! Unified compiled IR optical + decoder + diode verification suite.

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
    let quick = args.iter().any(|a| a == "--quick");
    let baseline = args.iter().any(|a| a == "--baseline");
    let strict = args.iter().any(|a| a == "--strict");
    let lockstep_only = args.iter().any(|a| a == "--lockstep-only");
    let skip_far = args.iter().any(|a| a == "--no-far");
    let extra_seeds: usize = args.windows(2).find(|w| w[0] == "--extra-seeds").and_then(|w| w[1].parse().ok()).unwrap_or(0);
    let adc_err_mv: f64 = args.windows(2).find(|w| w[0] == "--adc-err-mv").and_then(|w| w[1].parse().ok()).unwrap_or(50.0);
    let adc_clip_mv: f64 = args.windows(2).find(|w| w[0] == "--adc-clip-mv").and_then(|w| w[1].parse().ok()).unwrap_or(3100.0);

    let root = PathBuf::from(env!("CARGO_MANIFEST_DIR")).parent().unwrap().to_path_buf();
    let fixtures_dir = root.join("e2e/fixtures");
    let rom_path = root.join(".deps/idf-tools/tools/esp-rom-elfs/20241011/esp32s3_rev0_rom.elf");
    let fw_dir = root.join("build/firmware");
    let fw = FwConsts::load();
    let t0 = Instant::now();

    if lockstep_only {
        if suites::run_assembly_lockstep(&rom_path, &fw_dir, fw) != 0 {
            std::process::exit(1);
        }
        return;
    }

    println!(
        "ir_verify: sizeof(InfraredDecoder)={} B, cal_samples={}, cal_timeout={} us, mode={}",
        Decoder::sizeof(), fw.cal_samples, fw.cal_timeout_us,
        if quick { "quick" } else if baseline { "baseline" } else { "full" }
    );

    let base = SiliconChannel::default();
    let hw_fails = captures::run_hardware_captures(&fixtures_dir, fw);
    let boot_fails = captures::run_causal_bootstrap(&fixtures_dir);
    let cliff_fails = if quick { 0 } else { suites::run_cliff_table(&base, fw) };
    let (sweep_fails, enclosure_fails) = suites::run_sweep_and_torture(&base, fw, &fixtures_dir, quick);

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

    let (holdout_fails, _) = suites::run_profile_b_holdout(&base, fw);
    let far_fails = if skip_far { 0 } else { suites::run_quiet_far(&base, fw, if quick { 1.0 } else { 10.0 }) };
    let diode_fails = suites::run_diode_monte_carlo(adc_err_mv, adc_clip_mv);
    let lockstep_fails = if rom_path.is_file() && fw_dir.join("stickwalker.elf").is_file() {
        suites::run_assembly_lockstep(&rom_path, &fw_dir, fw)
    } else {
        println!("=== 8. Assembly Lockstep: SKIP (ROM or build/firmware not present) ===");
        0
    };

    let elapsed = t0.elapsed().as_secs_f64();
    let hard_fails = hw_fails + cliff_fails + enclosure_fails + diode_fails + lockstep_fails;
    // Generous regression-guard budgets so CI (including --quick without stickwalker.elf)
    // fails on genuine optical/FAR/bootstrap regressions without inviting per-case overfitting.
    // Profile B Sealed Holdout and general falsifier hits remain strictly non-gating telemetry.
    let (max_sweep, max_boot, max_far, max_cliff_false) = if quick {
        (25usize, 80usize, 10usize, 5usize)
    } else {
        (60usize, 80usize, 30usize, 25usize)
    };
    let budget_fails = usize::from(sweep_fails > max_sweep)
        + usize::from(boot_fails > max_boot)
        + usize::from(far_fails > max_far)
        + usize::from(falsifier_cliff_false > max_cliff_false);
    let total_fails = hard_fails + boot_fails + sweep_fails + falsifier_hits + falsifier_cliff_false
        + holdout_fails + far_fails;

    println!(
        "\nSUMMARY ({elapsed:.2}s): hard={hard_fails} [hw={hw_fails} cliff={cliff_fails} enc={enclosure_fails} diode={diode_fails} lockstep={lockstep_fails}] | budgets={budget_fails} [bootstrap={boot_fails}/{max_boot} sweep+torture={sweep_fails}/{max_sweep} cliff_false={falsifier_cliff_false}/{max_cliff_false} far={far_fails}/{max_far}] | telemetry [falsifier={falsifier_hits} holdout={holdout_fails}] | TOTAL={total_fails}"
    );
    if !baseline && (hard_fails != 0 || budget_fails != 0 || (strict && total_fails != 0)) {
        std::process::exit(1);
    }
}
