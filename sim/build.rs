fn main() {
    let out = std::env::var_os("OUT_DIR").unwrap();
    println!("cargo:rerun-if-env-changed=CC");
    println!("cargo:rerun-if-env-changed=AR");
    for path in ["native.py", "bench", "physics", "peers"] {
        println!("cargo:rerun-if-changed=../infrared/{path}");
    }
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
    use std::{env, path::PathBuf, process::Command};
    println!("cargo:rerun-if-env-changed=IDF_TOOLS_PATH");
    println!("cargo:rerun-if-changed=src/optical");
    let root = env::var_os("IDF_TOOLS_PATH")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("../.deps/idf-tools"));
    let tools = root.join("tools/xtensa-esp-elf/esp-14.2.0_20241119/xtensa-esp-elf/bin");
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let object = out.join("g5.o");
    // Same sources as the release and the fast lab. The test
    // independently drives both with arbitrary digital input.
    println!("cargo:rerun-if-changed=../main/infrared/measure.S");
    println!("cargo:rerun-if-changed=../main/infrared/radio.h");
    println!("cargo:rerun-if-changed=../infrared/qualify/sampler.c");
    println!("cargo:rerun-if-changed=../infrared/qualify/sampler.h");
    println!("cargo:rerun-if-changed=../main/infrared/read.c");
    assert!(Command::new(tools.join("xtensa-esp32s3-elf-as"))
        .arg("src/optical/schedule.S")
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
    cc::Build::new()
        .include("../pokewalker/include")
        .include("../infrared/physics")
        .include("../infrared/qualify")
        .file("../main/infrared/read.c")
        .file("../infrared/qualify/sampler.c")
        .file("src/optical/schedule.c")
        .std("c11")
        .compile("schedule");
}
