#[cfg(not(feature = "g5"))]
fn main() {}

#[cfg(feature = "g5")]
fn main() {
    use std::{env, fmt::Write, fs, path::PathBuf, process::Command};
    println!("cargo:rerun-if-env-changed=IDF_TOOLS_PATH");
    println!("cargo:rerun-if-changed=examples/g5.S");
    let root = env::var_os("IDF_TOOLS_PATH")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("../.deps/idf-tools"));
    let tools = root.join("tools/xtensa-esp-elf/esp-14.2.0_20241119/xtensa-esp-elf/bin");
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let object = out.join("g5.o");
    let mut programs = String::from("&[\n");
    let raw = [0, 600, 625, 624, 375, 250, 249, 200].map(|n| (n, 0, 0));
    for (cadence, packed, early) in
        raw.into_iter()
            .chain([(201, 1, 0), (600, 1, 0), (600, 1, 27), (600, 0, 27)])
    {
        let name = format!("programs-{cadence}-{packed}-{early}.bin");
        let compact = packed != 0;
        let dedicated = i32::from(cadence != 0);
        let padding = (cadence - 132).max(0);
        // Let the assembler spend any remaining float slots on delay.
        let slots = 63 + padding - 18 * packed - if early > 0 { 12 + early } else { 0 };
        let count = slots + 1;
        let assembled = Command::new(tools.join("xtensa-esp32s3-elf-as"))
            .args([
                "--no-transform",
                "--defsym",
                &format!("dedicated={dedicated}"),
                "--defsym",
                &format!("packed={packed}"),
                "--defsym",
                &format!("early={early}"),
                "--defsym",
                &format!("slots={slots}"),
                "-o",
            ])
            .arg(&object)
            .arg("examples/g5.S")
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
        writeln!(
            programs,
            r#"(({cadence},{compact},{early}), {count}, include_bytes!("{name}")),"#
        )
        .unwrap();
    }
    programs.push(']');
    fs::write(out.join("programs.rs"), programs).unwrap();
    for path in ["../infrared", "../tests/receiver", "examples/g5.c"] {
        println!("cargo:rerun-if-changed={path}");
    }
    cc::Build::new()
        .std("c11")
        .include("../infrared")
        .include("../tests/receiver")
        .files([
            "../infrared/light.c",
            "../infrared/node.c",
            "../infrared/peer.c",
            "../infrared/receive.c",
            "../infrared/stream.c",
            "../infrared/phase.c",
            "../infrared/joint.c",
            "../tests/receiver/reference.c",
            "../tests/receiver/world.c",
            "examples/g5.c",
        ])
        .compile("diode");
}
