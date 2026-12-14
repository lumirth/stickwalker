fn main() {
    let out = std::env::var_os("OUT_DIR").unwrap();
    println!("cargo:rerun-if-env-changed=CC");
    println!("cargo:rerun-if-env-changed=AR");
    for path in [
        "native.py",
        "bench",
        "physics",
        "peers",
        "instrument",
        "reader",
    ] {
        println!("cargo:rerun-if-changed=../infrared/{path}");
    }
    println!("cargo:rerun-if-changed=../tests/game.h");
    println!("cargo:rerun-if-changed=../pokewalker");
    assert!(std::process::Command::new("python3")
        .arg("../infrared/native.py")
        .arg(&out)
        .status()
        .unwrap()
        .success());
    println!("cargo:rustc-link-search=native={}", out.to_string_lossy());
    println!("cargo:rustc-link-lib=static=optical");
    #[cfg(feature = "g5")]
    assemble();
}

#[cfg(feature = "g5")]
fn assemble() {
    use std::{env, fmt::Write, fs, path::PathBuf, process::Command};
    println!("cargo:rerun-if-env-changed=IDF_TOOLS_PATH");
    println!("cargo:rerun-if-changed=../infrared/lx7");
    let root = env::var_os("IDF_TOOLS_PATH")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("../.deps/idf-tools"));
    let tools = root.join("tools/xtensa-esp-elf/esp-14.2.0_20241119/xtensa-esp-elf/bin");
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let object = out.join("g5.o");
    let mut programs = String::from("&[\n");
    let raw = [0, 600, 625, 624, 375, 250, 249, 200].map(|n| (n, 0, 0));
    for (cadence, packed, early, monitor) in raw
        .into_iter()
        .chain([(180, 1, 0), (600, 1, 27), (600, 0, 27)])
        .map(|(g, p, e)| (g, p, e, false))
        .chain([(249, 1, 0, true)])
        .chain((12..=144).step_by(3).map(|e| (249, 1, e, true)))
    {
        let name = format!("programs-{cadence}-{packed}-{early}-{monitor}.bin");
        let compact = packed != 0;
        let dedicated = i32::from(cadence != 0);
        let padding = (cadence - 132).max(0);
        // Let the assembler spend any remaining float slots on delay.
        let slots = 63 + padding - 18 * packed - if early > 0 { 12 + early } else { 0 };
        // All regular packed cadences share an APB phase. Allow longer
        // exposures for quiet calibration within the 11-bit span field.
        let variants = if compact && early == 0 && !monitor {
            1 + (2112 - cadence) / 3
        } else {
            1
        };
        let assembled = Command::new(tools.join("xtensa-esp32s3-elf-as"))
            .args([
                "--no-transform",
                "--defsym",
                &format!("dedicated={dedicated}"),
                "--defsym",
                &format!("packed={packed}"),
                "--defsym",
                &format!("last_input={}", if monitor { 6 } else { 5 }),
                "--defsym",
                &format!("early={early}"),
                "--defsym",
                &format!("slots={slots}"),
                "--defsym",
                &format!("variants={variants}"),
                "-o",
            ])
            .arg(&object)
            .arg("../infrared/lx7/sample.S")
            .status()
            .expect("Install the pinned Xtensa tools per docs/building.md");
        assert!(assembled.success());
        let binary = Command::new(tools.join("xtensa-esp32s3-elf-objcopy"))
            .args(["-O", "binary", "-j", ".text"])
            .arg(&object)
            .arg(out.join(&name))
            .status()
            .unwrap();
        assert!(binary.success());
        let bytes = fs::read(out.join(&name)).unwrap();
        let mut offset = 0;
        for i in 0..variants {
            let [size, pad, pull, reads, off, jump] = std::array::from_fn(|j| {
                let start = offset + 4 * j;
                u32::from_le_bytes(bytes[start..start + 4].try_into().unwrap()) as usize
            });
            let stride = cadence + 3 * i;
            assert_eq!(pull - pad, 2 * (slots + 3 * i) as usize);
            offset += 24;
            writeln!(
                programs,
                r#"Image {{ key: ({stride},{compact},{early},{monitor}), blob: include_bytes!("{name}"), offset: {offset}, size: {size}, pad: {pad}, pull: {pull}, reads: {reads}, off: {off}, jump: {jump} }},"#
            ).unwrap();
            offset += size;
        }
        assert_eq!(offset, bytes.len());
    }
    programs.push(']');
    fs::write(out.join("programs.rs"), programs).unwrap();
    // Same sources as the release and the fast lab. The test
    // independently drives both with arbitrary digital input.
    println!("cargo:rerun-if-changed=../main/infrared/measure.S");
    println!("cargo:rerun-if-changed=../main/infrared/radio.h");
    println!("cargo:rerun-if-changed=../infrared/qualify/sampler.c");
    println!("cargo:rerun-if-changed=../infrared/qualify/sampler.h");
    println!("cargo:rerun-if-changed=../main/infrared/read.c");
    assert!(Command::new(tools.join("xtensa-esp32s3-elf-as"))
        .arg("../infrared/lx7/schedule.S")
        .arg("-o")
        .arg(&object)
        .status()
        .unwrap()
        .success());
    assert!(Command::new(tools.join("xtensa-esp32s3-elf-objcopy"))
        .args(["-O", "binary", "-j", ".iram1"])
        .arg(&object)
        .arg(out.join("schedule.bin"))
        .status()
        .unwrap()
        .success());
    let mut cc = cc::Build::new();
    cc.include("../pokewalker/include")
        .file("../main/infrared/read.c")
        .file("../infrared/qualify/sampler.c")
        .file("../infrared/lx7/schedule.c");
    for group in ["physics", "peers", "reader", "instrument", "lx7"] {
        let dir = format!("../infrared/{group}");
        cc.include(dir);
    }
    for source in [
        "physics/light",
        "physics/node",
        "physics/voltage",
        "peers/peer",
        "reader/receive",
        "reader/stream",
        "reader/phase",
        "reader/joint",
        "reader/listen",
        "reader/clock_fit",
        "reader/headroom",
        "instrument/placement",
        "physics/specimen",
        "lx7/bridge",
    ] {
        cc.file(format!("../infrared/{source}.c"));
    }
    cc.std("c11").compile("diode");
}
