use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

fn parse_u32_define_opt(source: &str, name: &str) -> Option<u32> {
    for line in source.lines() {
        let trimmed = line.trim();
        if let Some(rest) = trimmed.strip_prefix("#define") {
            let mut parts = rest.split_whitespace();
            if parts.next() == Some(name) {
                if let Some(val) = parts.next() {
                    let clean = val.trim_end_matches(['u', 'U']);
                    if let Ok(n) = clean.parse::<u32>() {
                        return Some(n);
                    }
                }
            }
        }
    }
    None
}

fn parse_u32_define(source: &str, name: &str) -> u32 {
    parse_u32_define_opt(source, name)
        .unwrap_or_else(|| panic!("Missing #define {name}"))
}

fn check_recharge_unfenced(asm_source: &str) -> u32 {
    let start = asm_source
        .find(".Lrecharge_packed:")
        .expect("Missing .Lrecharge_packed in infrared_measure.S");
    let end = asm_source[start..]
        .find(".Lreturn:")
        .expect("Missing .Lreturn in infrared_measure.S");
    let block = &asm_source[start..start + end];
    let w1ts = block
        .find("GPIO_OUTPUT_ENABLE_SET")
        .expect("Missing GPIO_OUTPUT_ENABLE_SET in .Lrecharge_packed");
    let loop_end = block[w1ts..]
        .find(".Lnext_measurement")
        .expect("Missing .Lnext_measurement loop in .Lrecharge_packed");
    let window = &block[w1ts..w1ts + loop_end];
    if window.contains("memw") {
        0
    } else {
        1
    }
}

fn parse_diode_drive_params(diode_src: &str) -> (u32, u32) {
    let start = diode_src
        .find("bias_and_drive_check")
        .expect("Missing bias_and_drive_check in main/infrared/diode.c");
    let end = diode_src[start..]
        .find("restore(pin);")
        .expect("Missing restore(pin) in bias_and_drive_check");
    let block = &diode_src[start..start + end];
    let drive_cap = if block.contains("GPIO_DRIVE_CAP_3") {
        3
    } else if block.contains("GPIO_DRIVE_CAP_2") {
        2
    } else if block.contains("GPIO_DRIVE_CAP_1") {
        1
    } else if block.contains("GPIO_DRIVE_CAP_0") {
        0
    } else {
        panic!("Missing GPIO_DRIVE_CAP_* in bias_and_drive_check");
    };
    let mv_idx = block
        .find("mv >=")
        .expect("Missing mv >= threshold in bias_and_drive_check");
    let rest = block[mv_idx + 5..].trim_start();
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    let drive_mv: u32 = digits
        .parse()
        .expect("Failed parsing mv >= threshold in bias_and_drive_check");
    (drive_cap, drive_mv)
}

fn compile_c(cc: &str, src: &Path, obj: &Path, includes: &[PathBuf], defines: &[String]) {
    let mut cmd = Command::new(cc);
    cmd.args([
        "-std=c11",
        "-O3",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wno-unused-parameter",
        "-c",
    ]);
    for inc in includes {
        cmd.arg("-I").arg(inc);
    }
    for def in defines {
        cmd.arg(format!("-D{def}"));
    }
    cmd.arg(src).arg("-o").arg(obj);
    let status = cmd
        .status()
        .unwrap_or_else(|e| panic!("Failed to spawn {cc} for {}: {e}", src.display()));
    assert!(
        status.success(),
        "{cc} failed compiling {} with status {status}",
        src.display()
    );
}

/// Rebuild when path changes, and record it in OUT_DIR/watched.txt so a test
/// can check e2e/sources.txt lists everything this build reads.
fn watch(path: &Path) {
    use std::io::Write;
    println!("cargo:rerun-if-changed={}", path.display());
    let list = PathBuf::from(env::var("OUT_DIR").unwrap()).join("watched.txt");
    let mut file = fs::OpenOptions::new().create(true).append(true).open(list).unwrap();
    writeln!(file, "{}", path.display()).unwrap();
}

fn main() {
    let _ = fs::remove_file(PathBuf::from(env::var("OUT_DIR").unwrap()).join("watched.txt"));
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let root = manifest_dir.parent().unwrap().to_path_buf();
    let out_dir = PathBuf::from(env::var("OUT_DIR").unwrap());
    let ir_dir = root.join("main/infrared");
    let pw_inc = root.join("pokewalker/include");

    let esp32_src = fs::read_to_string(ir_dir.join("infrared_esp32.c"))
        .expect("Failed to read main/infrared/infrared_esp32.c");
    let cal_samples = parse_u32_define(&esp32_src, "NOISE_CALIBRATION_SAMPLES");
    let cal_timeout_us = parse_u32_define(&esp32_src, "NOISE_CALIBRATION_TIMEOUT_US");
    let timing_h = fs::read_to_string(ir_dir.join("infrared_timing.h"))
        .expect("Failed to read main/infrared/infrared_timing.h");
    let merge_window = parse_u32_define(&timing_h, "INFRARED_MERGE_WINDOW_CYCLES");
    let capture_batch = parse_u32_define(&timing_h, "INFRARED_CAPTURE_BATCH");
    fs::write(
        out_dir.join("firmware_timing.rs"),
        format!("/// infrared_timing.h's INFRARED_MERGE_WINDOW_CYCLES.\npub const FIRMWARE_MERGE_WINDOW: u32 = {merge_window};\n\
                 /// infrared_timing.h's INFRARED_CAPTURE_BATCH: readings per sampler call.\npub const FIRMWARE_CAPTURE_BATCH: u32 = {capture_batch};\n"),
    )
    .expect("Failed to write firmware_timing.rs");
    let asm_src = fs::read_to_string(ir_dir.join("infrared_measure.S"))
        .expect("Failed to read main/infrared/infrared_measure.S");
    let recharge_unfenced = check_recharge_unfenced(&asm_src);
    let diode_h = fs::read_to_string(ir_dir.join("diode.h"))
        .expect("Failed to read main/infrared/diode.h");
    let (diode_drive_cap, diode_drive_mv) = match (
        parse_u32_define_opt(&diode_h, "DIODE_WEAK_DRIVE_CAP"),
        parse_u32_define_opt(&diode_h, "DIODE_WEAK_DRIVE_MV"),
    ) {
        (Some(cap), Some(mv)) => (cap, mv),
        _ => {
            let diode_src = fs::read_to_string(ir_dir.join("diode.c"))
                .expect("Failed to read main/infrared/diode.c");
            parse_diode_drive_params(&diode_src)
        }
    };

    let mut c_sources = vec![
        ir_dir.join("infrared_decoder.c"),
        manifest_dir.join("c_shim/ir_verify_shim.c"),
    ];
    // Older trees split the decoder (ir_framer.c); compile what the tree has.
    for extra in ["ir_physics.c", "infrared_session.c", "ir_framer.c"] {
        let p = ir_dir.join(extra);
        if p.exists() {
            c_sources.push(p);
        }
    }

    for watched in [
        ir_dir.join("infrared_decoder.c"),
        ir_dir.join("infrared_decoder.h"),
        ir_dir.join("ir_physics.c"),
        ir_dir.join("ir_physics.h"),
        ir_dir.join("infrared_session.c"),
        ir_dir.join("infrared_session.h"),
        ir_dir.join("infrared_calibration.h"),
        ir_dir.join("infrared_timing.h"),
        ir_dir.join("diode.h"),
        ir_dir.join("diode.c"),
        ir_dir.join("infrared_esp32.c"),
        ir_dir.join("infrared_measure.S"),
        manifest_dir.join("c_shim/ir_verify_shim.c"),
    ] {
        watch(&watched);
    }

    let cc = env::var("CC").unwrap_or_else(|_| "cc".to_string());
    let includes = vec![ir_dir, pw_inc];
    let defines = vec![
        format!("CALIBRATION_SAMPLES={cal_samples}u"),
        format!("CALIBRATION_TIMEOUT_US={cal_timeout_us}u"),
        format!("RECHARGE_UNFENCED={recharge_unfenced}"),
        format!("DIODE_DRIVE_CAP={diode_drive_cap}u"),
        format!("DIODE_DRIVE_MV={diode_drive_mv}u"),
    ];
    let mut objs = Vec::new();
    for (idx, src) in c_sources.iter().enumerate() {
        let stem = src.file_stem().unwrap().to_string_lossy();
        let obj = out_dir.join(format!("{idx}_{stem}.o"));
        compile_c(&cc, src, &obj, &includes, &defines);
        objs.push(obj);
    }

    let lib = out_dir.join("libir_firmware.a");
    let _ = fs::remove_file(&lib);
    let mut ar = Command::new("ar");
    ar.arg("rcs").arg(&lib);
    for obj in &objs {
        ar.arg(obj);
    }
    let status = ar.status().expect("Failed to run ar");
    assert!(status.success(), "ar rcs failed with {status}");

    println!("cargo:rustc-link-search=native={}", out_dir.display());
    println!("cargo:rustc-link-lib=static=ir_firmware");

    build_upstream_walker(&cc, &root, &manifest_dir, &out_dir);
}

/// The retail Pokéwalker peer: the unmodified upstream protocol, EEPROM driver,
/// support library, friend records and globals, built for the host with the
/// H8 data model and a block-counting clock (c_shim/upstream_walker).
fn build_upstream_walker(cc: &str, root: &Path, manifest_dir: &Path, out_dir: &Path) {
    let upstream = root.join("pokewalker/upstream");
    let shim = manifest_dir.join("c_shim/upstream_walker");
    if !upstream.join("src/support/ir.c").exists() {
        return;
    }
    let sources = [
        "src/support/ir.c",
        "src/support/lib_common.c",
        "src/application/pw_friend.c",
        "src/globals.c",
        "src/application/pw_eeprom_m95512_io.c",
        "src/application/pw_eeprom_m95512_bus.c",
    ];
    let common = |cmd: &mut Command| {
        cmd.args(["-std=c11", "-O1", "-fno-unroll-loops", "-fno-vectorize", "-fno-slp-vectorize", "-include"])
            .arg(shim.join("prelude.h"))
            .arg("-I")
            .arg(&shim)
            .arg("-I")
            .arg(upstream.join("include"));
    };
    let mut objs = Vec::new();
    for (index, source) in sources.iter().enumerate() {
        let src = upstream.join(source);
        let obj = out_dir.join(format!("uw{index}_{}.o", src.file_stem().unwrap().to_string_lossy()));
        let mut cmd = Command::new(cc);
        common(&mut cmd);
        // The walker's own sources: their warnings are upstream's. Every basic
        // block calls the walker's clock.
        cmd.args(["-w", "-fsanitize-coverage=bb,no-prune,trace-pc-guard", "-c"]).arg(&src).arg("-o").arg(&obj);
        assert!(cmd.status().expect("Failed to spawn cc").success(), "cc failed on {}", src.display());
        objs.push(obj);
        watch(&src);
    }
    let host = shim.join("upstream_walker.c");
    let obj = out_dir.join("uw_host.o");
    let mut cmd = Command::new(cc);
    common(&mut cmd);
    cmd.args(["-Wall", "-Wextra", "-Werror", "-Wno-unknown-pragmas", "-Wno-pragma-pack", "-c"]).arg(&host).arg("-o").arg(&obj);
    assert!(cmd.status().expect("Failed to spawn cc").success(), "cc failed on {}", host.display());
    objs.push(obj);
    for watched in ["upstream_walker.c", "prelude.h", "machine.h", "startup/iodefine.h"] {
        watch(&shim.join(watched));
    }
    watch(&upstream.join("include"));
    let lib = out_dir.join("libupstream_walker.a");
    let _ = fs::remove_file(&lib);
    let status = Command::new("ar").arg("rcs").arg(&lib).args(&objs).status().expect("Failed to run ar");
    assert!(status.success(), "ar rcs failed with {status}");
    println!("cargo:rustc-link-lib=static=upstream_walker");
}
