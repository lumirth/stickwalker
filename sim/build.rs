#[cfg(not(feature = "g5"))]
fn main() {}

#[cfg(feature = "g5")]
fn main() {
    use std::{env, path::PathBuf, process::Command};
    println!("cargo:rerun-if-env-changed=IDF_TOOLS_PATH");
    println!("cargo:rerun-if-changed=examples/g5.S");
    let root = env::var_os("IDF_TOOLS_PATH")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("../.deps/idf-tools"));
    let tools = root.join("tools/xtensa-esp-elf/esp-14.2.0_20241119/xtensa-esp-elf/bin");
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let object = out.join("g5.o");
    for dedicated in 0..=1 {
        let assembled = Command::new(tools.join("xtensa-esp32s3-elf-as"))
            .args([
                "--no-transform",
                "--defsym",
                &format!("dedicated={dedicated}"),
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
            .arg(out.join(format!("programs-{dedicated}.bin")))
            .status()
            .unwrap();
        assert!(binary.success());
    }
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
            "../tests/receiver/reference.c",
            "../tests/receiver/world.c",
            "examples/g5.c",
        ])
        .compile("diode");
}
