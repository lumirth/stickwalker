//! The environment variables the e2e binaries read. `var` and `var_os` refuse a
//! name missing here; `--help` prints these lists.

/// Read by `ir_verify`.
pub const IR_VERIFY: &[(&str, &str)] = &[
    ("IR_ONLY", "TEXT[|TEXT...]: run only the Tier 1 cases whose label contains one"),
    ("IR_DUMP", "FILE, or DIR/ for one file per case: pulses, readings and bytes, for e2e/ir_replay.py"),
    ("IR_SETTLE_DUMP", "DIR/: each settle turn as an IR_DUMP file"),
    ("IR_PROBE", "ambient,signal[,seeds[,flicker_pp_ua[,floor]]]: add cases at that light (label probe)"),
    ("IR_JOINT_DRAWS", "N: how many channels the joint falsifier draws"),
    ("IR_JOINT_SEED", "HEX: draw the joint falsifier's channels from this seed"),
    ("IR_JOINT_ZERO", "ripple,jitter,...: draw the same joint channels without those components"),
    ("IR_MERGE_WINDOW", "CYCLES: the sampler model's merge window"),
    ("JOINT_ONLY", "run only the joint falsifier"),
    ("FAR_ONLY", "run only the quiet-line false-byte check"),
    ("FAR_DUMP", "DIR: write each quiet-line run that made a false byte"),
    ("HOST_ONLY", "run only the host sections: captures, bootstrap, quiet line"),
    ("BOOT_DUMP", "DIR: keep bootstrap trial 0's cases and each failing one"),
    ("LOCKSTEP_PATHS", "print each sampler path's cycles from crossing to release"),
    ("HANG_SNAP", "DIR: snapshot the firmware rig before the receiver opens"),
    ("HANG_TRACE", "print where the firmware rig's cores are while it connects"),
    ("HEADROOM_SIGS", "uA,...: the CPU check's signals (with --sweeps-only)"),
    ("HEADROOM_AMB", "uA,...: the CPU check's ambient light"),
    ("HEADROOM_LENS", "BYTES,...: the CPU check's packet lengths"),
    ("HEADROOM_WIRES", "the CPU check's wire timings"),
    ("HEADROOM_PAD", "the CPU check's pad"),
    ("HEADROOM_CURVE", "print the ring backlog each millisecond of the CPU check"),
    ("HEADROOM_SETTLE_CURVE", "print the ring backlog each millisecond while the receiver settles"),
    ("HEADROOM_PC", "print CPU0's location each millisecond of the CPU check"),
    ("HEADROOM_PROFILE", "histogram CPU0's location by function over the CPU check"),
    ("HEADROOM_BLOCKS", "count CPU0's instructions by function over the CPU check"),
    ("HEADROOM_CAUSES", "split CPU0's priced cycles by cause over the CPU check (single-steps)"),
    ("HEADROOM_BLOCK_PCS", "with HEADROOM_BLOCKS, count by address too"),
    ("HEADROOM_IPC", "print CPU0's instructions per cycle each millisecond"),
    ("HEADROOM_STEP", "CYCLES: run the CPU check in host steps of this size"),
    ("HEADROOM_DRAW", "N: run only this draw of each CPU-check scenario"),
];

/// Read by the journey rig (`stickwalker-e2e`, run by `e2e/journeys.py` and `e2e/connections.py`).
pub const RIG: &[(&str, &str)] = &[
    ("STICK_IR_PATH", "the receiver circuit: nominal, weak, weak-low-trip, high-trip, wide-pad, slow-pad, slow-pad-low-trip, lamp-room, bright or daylight"),
    ("STICK_IR_PATH_B", "the second Stick's receiver circuit"),
    ("STICK_PAD_PARAMS", "C_pF,Rpd_k,Rpu_k,trip_V,hyst_V,vdd_V,Rc_ohm,nmos: the pad, overriding the path's"),
    ("STICK_SIGNAL_UA", "uA: the peer's signal, overriding the path's"),
    ("STICK_AMBIENT_UA", "uA: the ambient light, overriding the path's"),
    ("STICK_STARTUP_AMBIENT_UA", "uA: the ambient light while the receiver calibrates"),
    ("STICK_PWM_LIGHT_UA", "uA: add a PWM lamp"),
    ("STICK_PWM_LIGHT_HZ", "the PWM lamp's frequency"),
    ("STICK_PWM_LIGHT_DUTY", "the PWM lamp's duty"),
    ("STICK_APPROACH_MS", "MS: bring the peer in from far over this long"),
    ("STICK_HAND_WOBBLE", "move the peer as a hand does"),
    ("STICK_CONTACT_OHM", "OHM: a loose header contact"),
    ("STICK_DIODE_FAULT", "short, open or reversed: a wiring fault"),
    ("STICK_SELF_ECHO", "the Stick sees its own emitter"),
    ("STICK_CR2032_DROOP", "FRACTION: the peer's coin cell sags under its emitter"),
    ("STICK_CLOCK_SKEW_PPM", "PPM: the peer's bit clock"),
    ("STICK_CLOCK_SKEW_PPM_B", "PPM: the second Stick's bit clock"),
    ("STICK_TX_STRETCH_CYCLES", "CYCLES: stretch the Stick's emitted pulses"),
    ("STICK_TX_STRETCH_CYCLES_B", "CYCLES: stretch the second Stick's pulses"),
    ("STICK_INTER_BYTE_GAP_US", "US: the peer's idle between bytes"),
    ("STICK_AIM_DELAY_MS", "MS: aim the peer this long after Connect"),
    ("STICK_FAST_REPLY", "the peer replies after 140 us"),
    ("STICK_DS_VBLANK_JITTER", "the peer's replies jitter with the DS's vblank"),
    ("STICK_EXPECT_NOMINAL_TX", "fail if the Stick's pulses are not nominal"),
    ("STICK_DROP_IR_ACK", "lose the peer's first acknowledgement"),
    ("STICK_DROP_PULSE_IN_REPLY", "N: drop pulse N of a reply"),
    ("STICK_LOSE_COMMIT_REPLY", "lose the peer's commit reply"),
    ("STICK_CORRUPT_BEFORE_COMMIT", "corrupt a packet before the commit"),
    ("STICK_TEAR_COMMIT", "upload or ...: cut power during that write"),
    ("STICK_FORCE_COLLISION", "the peer collides on discovery"),
    ("STICK_RETAIL_RESPONDER", "the peer answers as a retail walker"),
    ("STICK_RETAIL_SYMMETRIC", "the peer times its replies as a retail walker"),
    ("STICK_SLOW_PEER_EEPROM", "the peer's EEPROM is slow"),
    ("STICK_UPSTREAM_PEER", "retail-peer: the peer runs the original walker ROM"),
    ("STICK_UPSTREAM_STATES", "N: the original walker's emulated states per block"),
    ("STICK_UPSTREAM_LOG", "print the original walker's lost bytes"),
    ("STICK_PEER_EEPROM", "FILE: the peer's EEPROM"),
    ("STICK_COURSE_EEPROM", "FILE: the course EEPROM for send"),
    ("STICK_PEER_COMPACT", "peers: skip the fixed waits between the three links"),
    ("STICK_PEER_STAGGER_MS", "MS: press Connect on the second Stick this much later"),
    ("STICK_USB_POLL_DURING_IR", "Desktop polls status during infrared"),
    ("STICK_PLUG_ON_SEND", "plug USB in during send"),
    ("STICK_UNPLUG_ON_SEND", "unplug USB during send"),
    ("STICK_POWER", "usb, battery or ...: how the Stick is powered"),
    ("STICK_POWER_B", "the second Stick's power"),
    ("STICK_POWER_BASELINE", "pocket-walk: skip the budget checks, for firmware before FIFO batching"),
    ("STICK_BOOST_MV", "MV: the boost converter's output"),
    ("STICK_USB_MV", "MV: the USB supply"),
    ("STICK_SEED", "N: the optics' noise seed"),
    ("STICK_CONNECTION", "price the connection's optics as a connection scenario does"),
    ("STICK_PRICE_CPU0", "price CPU0's branches and cache, as on silicon"),
    ("STICK_CACHE_TIMING", "price flash-cache misses on the second Stick"),
    ("STICK_TIMING", "maximum: the flash's worst-case program and erase times"),
    ("STICK_IMU_PPM", "PPM: the motion sensor's clock"),
    ("STICK_MAC", "HEX: the Stick's MAC"),
    ("STICK_WALK_TRACE", "varied: a walk of varying cadence"),
    ("STICK_MOTION_REFERENCE", "drain the motion FIFO at the game's cadence, as the reference"),
    ("STICK_MOTION_COMPARE", "stop the motion journey after the comparison"),
    ("STICK_KEEP_FLASH", "write flash.bin to the output directory"),
    ("STICK_VERIFY_TRACE", "read the receiver trace back over USB and check it"),
    ("STICK_OBS_LOG", "FILE: every sampler observation, and the decoder's state each ms, for obs_replay.py"),
    ("STICK_PULSE_LOG", "FILE: every light pulse the optics schedule"),
    ("SIM_STOP_US", "US: stop the host this often (results must not change)"),
    ("SIM_STOP_DUMP", "FILE: the cores' state at each stop"),
];

/// Read by both.
pub const SHARED: &[(&str, &str)] = &[
    ("STICK_ALLOW_STALE", "1: run a binary built from other sources than the tree's"),
];

fn known(name: &str) -> bool {
    [IR_VERIFY, RIG, SHARED].iter().any(|list| list.iter().any(|(n, _)| *n == name))
}

fn check(name: &str) {
    assert!(known(name), "{name} is read but not listed in e2e/src/knobs.rs: add it there with what it does");
}

pub fn var(name: &str) -> Result<String, std::env::VarError> {
    check(name);
    std::env::var(name)
}

pub fn var_os(name: &str) -> Option<std::ffi::OsString> {
    check(name);
    std::env::var_os(name)
}

/// The variables a binary reads, one a line.
pub fn help(list: &[(&str, &str)]) -> String {
    let width = list.iter().chain(SHARED).map(|(n, _)| n.len()).max().unwrap_or(0);
    list.iter().chain(SHARED).map(|(n, d)| format!("  {n:width$}  {d}\n")).collect()
}

#[cfg(test)]
mod tests {
    use std::path::Path;

    fn sources(dir: &Path, out: &mut Vec<(String, String)>) {
        for entry in std::fs::read_dir(dir).unwrap() {
            let path = entry.unwrap().path();
            if path.is_dir() {
                sources(&path, out);
            } else if path.extension().is_some_and(|e| e == "rs") && !path.ends_with("knobs.rs") {
                out.push((path.display().to_string(), std::fs::read_to_string(&path).unwrap()));
            }
        }
    }

    #[test]
    fn every_variable_read_is_listed_and_every_one_listed_is_read() {
        let mut files = Vec::new();
        sources(&Path::new(env!("CARGO_MANIFEST_DIR")).join("src"), &mut files);
        let mut read = Vec::new();
        for (path, text) in &files {
            for bad in ["env::var(", "env::var_os("] {
                assert!(!text.contains(bad), "{path} calls {bad}...): read it with knobs::var or knobs::var_os and list it in e2e/src/knobs.rs");
            }
            for call in ["knobs::var(\"", "knobs::var_os(\""] {
                for rest in text.split(call).skip(1) {
                    let name = &rest[..rest.find('"').unwrap()];
                    assert!(super::known(name), "{path} reads {name}: list it in e2e/src/knobs.rs with what it does");
                    read.push(name.to_string());
                }
            }
        }
        for (name, _) in super::IR_VERIFY.iter().chain(super::RIG).chain(super::SHARED) {
            let quoted = format!("\"{name}\"");
            assert!(files.iter().any(|(_, t)| t.contains(&quoted)), "{name} is listed in e2e/src/knobs.rs but nothing reads it: remove it");
        }
    }
}
