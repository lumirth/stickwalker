use stickwalker_e2e::{
    clock, energy, gameplay, management, optics::{DiodeFault, PathModel, TornWrite}, peer,
    recovery, speaker, upstream_walker, walkers, Rig, CYCLES_PER_MS, SAVE,
};

use emu_core::bus::Bus;
use esp_soc::SocBus;
use std::env;
use std::fs;
use std::path::{Path, PathBuf};

const FLASH_BYTES: usize = 8 << 20;
const APP: usize = 0x10000;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = env::args().collect();
    if args.iter().any(|a| a == "--help" || a == "-h") {
        print!("usage: stickwalker-e2e ROM.elf firmware-directory seed-or-flash.bin journey output-directory\n\n\
                Environment:\n{}", stickwalker_e2e::knobs::help(stickwalker_e2e::knobs::RIG));
        return Ok(());
    }
    if !(6..=7).contains(&args.len()) {
        return Err(
            "usage: stickwalker-e2e ROM.elf firmware-directory seed-or-flash.bin journey output-directory"
                .into(),
        );
    }
    let firmware = PathBuf::from(&args[2]);
    let journey = args[4].as_str();
    if journey == "clock" {
        return clock::check(&fs::read(&args[1])?).map_err(Into::into);
    }
    let seed = fs::read(&args[3])?;
    let output = PathBuf::from(&args[5]);
    fs::create_dir_all(&output)?;
    let full_flash = seed.len() == FLASH_BYTES;
    let mut image = if full_flash {
        seed.clone()
    } else {
        vec![0xff; FLASH_BYTES]
    };
    for (offset, path) in [
        (0, "bootloader/bootloader.bin"),
        (0x8000, "partition_table/partition-table.bin"),
    ] {
        let data = fs::read(firmware.join(path))?;
        image[offset..offset + data.len()].copy_from_slice(&data);
    }
    let app = fs::read(firmware.join("stickwalker.bin"))?;
    image[APP..APP + app.len()].copy_from_slice(&app);
    if journey == "usb-recovery" {
        image[0] = 0;
    }
    if !full_flash {
        if seed.len() != 65_536 {
            return Err("Pass a native 64 KiB Pokéwalker EEPROM image".into());
        }
        image[SAVE..SAVE + seed.len()].copy_from_slice(&seed);
    }
    let battery_journey = matches!(journey, "pocket-walk" | "depleted" | "low-battery-audio" | "watchdog-loop");
    let (usb, external_5v) = match stickwalker_e2e::knobs::var("STICK_POWER").as_deref() {
        Ok("usb") => (true, false),
        Ok("battery") => (false, false),
        Ok("expansion") => (false, true),
        Err(env::VarError::NotPresent) => (!battery_journey, false),
        _ => return Err("Unknown STICK_POWER".into()),
    };
    let mut rig = Rig::new(
        &fs::read(&args[1])?,
        &image,
        usb,
        matches!(journey, "watchdog-loop" | "usb-recovery"),
        if journey == "depleted" || stickwalker_e2e::knobs::var_os("STICK_UNPLUG_ON_SEND").is_some() {
            3150
        } else if journey == "low-battery-audio" {
            3400
        } else {
            3910
        },
    )?;
    rig.pm.borrow_mut().external_5v = external_5v;
    if let Ok(mv) = stickwalker_e2e::knobs::var("STICK_USB_MV") {
        let mv: u16 = mv.parse()?;
        let mut pm = rig.pm.borrow_mut();
        pm.usb_mv = mv;
        pm.boost_mv = mv;
    }
    if let Ok(mv) = stickwalker_e2e::knobs::var("STICK_BOOST_MV") {
        rig.pm.borrow_mut().boost_mv = mv.parse()?;
    }
    let diode_fault = match stickwalker_e2e::knobs::var("STICK_DIODE_FAULT").as_deref() {
        Ok("short") => DiodeFault::ShortGnd,
        Ok("reversed") => DiodeFault::Reversed,
        Ok("short-5v") => DiodeFault::Short5V,
        Err(env::VarError::NotPresent) => DiodeFault::None,
        _ => return Err("Unknown STICK_DIODE_FAULT".into()),
    };
    rig.optics.borrow_mut().diode_fault = diode_fault;
    if let Ok(ohm) = stickwalker_e2e::knobs::var("STICK_CONTACT_OHM") {
        rig.optics.borrow_mut().contact_ohm = ohm.parse()?;
    }
    if let Ok(frac) = stickwalker_e2e::knobs::var("STICK_CR2032_DROOP") {
        rig.optics.borrow_mut().cr2032_droop_frac = frac.parse()?;
    }
    if stickwalker_e2e::knobs::var_os("STICK_DROP_IR_ACK").is_some() {
        rig.optics.borrow_mut().drop_ir_ack_once = true;
    }
    if let Ok(ua) = stickwalker_e2e::knobs::var("STICK_SIGNAL_UA") {
        rig.optics.borrow_mut().signal_override_ua = Some(ua.parse()?);
    }
    if let Ok(ua) = stickwalker_e2e::knobs::var("STICK_AMBIENT_UA") {
        rig.optics.borrow_mut().ambient_override_ua = Some(ua.parse()?);
    }
    if let Ok(spec) = stickwalker_e2e::knobs::var("STICK_PAD_PARAMS") {
        // Format: C_pF,Rpd_k,Rpu_k,trip_V,hyst_V,vdd_V,Rc_ohm,nmos(0/1)
        let parts: Vec<f64> = spec
            .split(',')
            .map(|s| s.trim().parse::<f64>())
            .collect::<Result<_, _>>()?;
        if parts.len() != 8 {
            return Err("STICK_PAD_PARAMS needs 8 comma-separated numbers".into());
        }
        rig.optics.borrow_mut().pad_override = Some(stickwalker_e2e::pad_physics::PadParams {
            capacitance_pf: parts[0],
            r_pd_kohm: parts[1],
            r_pu_kohm: parts[2],
            trip_v: parts[3],
            hyst_v: parts[4],
            vdd_v: parts[5],
            contact_ohm: parts[6],
            nmos_pulldown: parts[7] != 0.0,
            nonlinear_cap: true,
            drive_cap: 2,
        });
    }
    let aim_delay_ms: u64 = stickwalker_e2e::knobs::var("STICK_AIM_DELAY_MS")
        .ok()
        .map(|v| v.parse())
        .transpose()?
        .unwrap_or(0);
    let expect_nominal_tx = stickwalker_e2e::knobs::var_os("STICK_EXPECT_NOMINAL_TX").is_some();
    if stickwalker_e2e::knobs::var_os("STICK_DS_VBLANK_JITTER").is_some() {
        rig.optics.borrow_mut().ds_vblank_jitter = true;
    }
    if let Ok(gap) = stickwalker_e2e::knobs::var("STICK_INTER_BYTE_GAP_US") {
        rig.optics.borrow_mut().inter_byte_gap_us = gap.parse()?;
    }
    if let Ok(ms) = stickwalker_e2e::knobs::var("STICK_APPROACH_MS") {
        rig.optics.borrow_mut().approach_ms = ms.parse()?;
    }
    let path = match stickwalker_e2e::knobs::var("STICK_IR_PATH").as_deref() {
        Ok("weak") => PathModel::Weak,
        Ok("weak-low-trip") => PathModel::WeakLowTrip,
        Ok("high-trip") => PathModel::HighTrip,
        Ok("wide-pad") => PathModel::WidePad,
        Ok("slow-pad") => PathModel::SlowPad,
        Ok("slow-pad-low-trip") => PathModel::SlowPadLowTrip,
        Ok("lamp-room") => PathModel::LampRoom,
        Ok("bright") => PathModel::Bright,
        Ok("daylight") => PathModel::Daylight,
        Ok("nominal") | Err(env::VarError::NotPresent) => PathModel::Nominal,
        _ => return Err("Unknown STICK_IR_PATH".into()),
    };
    rig.optics.borrow_mut().path = path;
    if let Ok(ua) = stickwalker_e2e::knobs::var("STICK_PWM_LIGHT_UA") {
        let mut opt = rig.optics.borrow_mut();
        opt.pwm_ua = ua.parse()?;
        opt.pwm_hz = stickwalker_e2e::knobs::var("STICK_PWM_LIGHT_HZ")
            .ok()
            .map(|v| v.parse())
            .transpose()?
            .unwrap_or(4000.0);
        opt.pwm_duty = stickwalker_e2e::knobs::var("STICK_PWM_LIGHT_DUTY")
            .ok()
            .map(|v| v.parse())
            .transpose()?
            .unwrap_or(0.35);
    }
    if matches!(path, PathModel::Bright) || stickwalker_e2e::knobs::var_os("STICK_SELF_ECHO").is_some() {
        rig.optics.borrow_mut().self_echo = true;
        rig.machine.bus.periph.rmt.stream_symbols = true;
    }
    if stickwalker_e2e::knobs::var_os("STICK_CORRUPT_BEFORE_COMMIT").is_some() {
        rig.optics.borrow_mut().corrupt_before_commit = true;
    }
    if let Ok(skew) = stickwalker_e2e::knobs::var("STICK_CLOCK_SKEW_PPM") {
        rig.optics.borrow_mut().clock_skew_ppm = skew.parse()?;
    }
    if let Ok(stretch) = stickwalker_e2e::knobs::var("STICK_TX_STRETCH_CYCLES") {
        rig.optics.borrow_mut().tx_stretch_cycles = stretch.parse()?;
    }
    if stickwalker_e2e::knobs::var_os("STICK_HAND_WOBBLE").is_some() {
        rig.optics.borrow_mut().hand_wobble = true;
    }
    let startup_ambient_ua: Option<f64> = stickwalker_e2e::knobs::var("STICK_STARTUP_AMBIENT_UA")
        .ok()
        .map(|v| v.parse())
        .transpose()?;
    if stickwalker_e2e::knobs::var_os("STICK_CACHE_TIMING").is_some() {
        rig.machine
            .bus
            .enable_approximate_cache(esp32s3::approximate_cache::CacheConfig::default());
        rig.machine.bus.set_approximate_cache_fast_internal(true);
    }
    if stickwalker_e2e::knobs::var_os("STICK_CONNECTION").is_some() || stickwalker_e2e::knobs::var_os("STICK_SEED").is_some() {
        rig.optics.borrow_mut().stress_seed =
            stickwalker_e2e::knobs::var("STICK_SEED").unwrap_or("1".into()).parse()?;
    }
    let synthetic_pair = journey == "pair" && args.get(6).is_none();
    if matches!(journey, "send" | "return" | "gift" | "reset-all" | "reject" | "retail-peer")
        || synthetic_pair
    {
        let course = if journey == "send" || synthetic_pair {
            let data = fs::read(stickwalker_e2e::knobs::var("STICK_COURSE_EEPROM")?)?;
            if data.len() != 65536 {
                return Err("Course source must be a native EEPROM image".into());
            }
            Some(data)
        } else {
            None
        };
        let trainer = stickwalker_e2e::knobs::var("STICK_PEER_EEPROM")
            .ok()
            .map(fs::read)
            .transpose()?;
        if trainer.as_ref().is_some_and(|data| data.len() != 65536) {
            return Err("Peer status source must be a native EEPROM image".into());
        }
        let status = match trainer.as_deref() {
            Some(status) => status,
            None if !full_flash => &seed,
            None => return Err(
                "Pass the paired trainer's EEPROM in STICK_PEER_EEPROM when booting a flash image"
                    .into(),
            ),
        };
        let mut peer = peer::Peer::open(
            match journey {
                "pair" => "pair",
                "send" => "put",
                "return" => "back",
                "gift" => "gift",
                "reset-all" => "reset-all",
                "reject" => "reject",
                _ => "retail-peer",
            },
            status,
            course.as_ref().map(|image| &image[0x8f00..0x8f00 + 10430]),
        )?;
        if stickwalker_e2e::knobs::var_os("STICK_RETAIL_RESPONDER").is_some() {
            peer.retail_responder = true;
        }
        if stickwalker_e2e::knobs::var_os("STICK_RETAIL_SYMMETRIC").is_some() {
            peer.retail_symmetric = true;
        }
        if stickwalker_e2e::knobs::var_os("STICK_FORCE_COLLISION").is_some() {
            peer.force_collision = true;
        }
        if stickwalker_e2e::knobs::var_os("STICK_SLOW_PEER_EEPROM").is_some() {
            peer.slow_eeprom = true;
        }
        let mut optics = rig.optics.borrow_mut();
        optics.peer = Some(peer);
        optics.cut = match stickwalker_e2e::knobs::var("STICK_TEAR_COMMIT").as_deref() {
            Ok("upload") => Some(TornWrite::Upload),
            Ok("publish") => Some(TornWrite::Publish),
            Err(env::VarError::NotPresent) => None,
            _ => return Err("Unknown STICK_TEAR_COMMIT".into()),
        };
        optics.lose_commit_reply = stickwalker_e2e::knobs::var_os("STICK_LOSE_COMMIT_REPLY").is_some();
        optics.drop_frame_pulse = stickwalker_e2e::knobs::var("STICK_DROP_PULSE_IN_REPLY")
            .ok()
            .map(|v| v.parse())
            .transpose()?;
    } else if let Some(trace) = args.get(6).filter(|_| journey == "pair") {
        rig.optics.borrow_mut().trace(Path::new(trace))?;
    }
    rig.machine
        .add_symbols(&fs::read(firmware.join("stickwalker.elf"))?)?;
    let receiver_addr = rig.symbol("receiver")?;
    if journey == "walkers" {
        return walkers::run(
            rig,
            &fs::read(&args[1])?,
            &fs::read(firmware.join("stickwalker.elf"))?,
            &fs::read(args.get(6).ok_or("Pass the second walker flash image")?)?,
            &output,
        );
    }
    let result = (|| -> Result<(), Box<dyn std::error::Error>> {
        if journey == "usb-recovery" {
            rig.run(250)?;
            rig.connect_downloader_over_usb()?;
            let bootloader = fs::read(firmware.join("bootloader/bootloader.bin"))?;
            recovery::repair(&mut rig, &[(0, &bootloader)])?;
            rig.snapshot(&output, "recovered")?;
            return Ok(());
        }
        if journey == "sound-and-colors" {
            rig.imu.borrow_mut().chip_id = 0; // IMU identity is unavailable at boot.
        }
        rig.run(2200)?;
        if journey == "management" { return management::check(&mut rig, &output); }
        if journey == "depleted" {
            if !rig.pm.borrow().power_cut || rig.pm.borrow().rail() {
                return Err("Depleted Stick did not request PM1 power-off".into());
            }
            let saved = rig.machine.bus.flash[SAVE..].to_vec();
            rig.run(10000)?;
            if rig.machine.bus.flash[SAVE..] != saved {
                return Err("Powered-off Stick continued writing its save".into());
            }
            // A charged cell can start through Power, without a USB cable.
            rig.pm.borrow_mut().battery_mv = 3910;
            rig.pm.borrow_mut().next_battery_sample = 0;
            rig.press("power")?;
            rig.run(1800)?;
            if rig.pm.borrow().power_cut || rig.frame().iter().all(|&p| p == 0) {
                return Err("Power did not restart a charged Stick after PM1 shutdown".into());
            }
            rig.usb_power(false, 3150);
            rig.run(3500)?;
            if !rig.pm.borrow().power_cut {
                return Err("Battery depletion during gameplay did not shut down".into());
            }
            rig.usb_power(true, 3150);
            rig.run(1800)?;
            rig.snapshot(&output, "plugged-in")?;
            if !rig.frame().iter().any(|&p| p != 0) || rig.machine.bus.sleeping {
                return Err("Plugging in did not return to the walker".into());
            }
            // A wall charger arrives after the screen turns off for the low-battery save.
            rig.usb_power(false, 3150);
            for _ in 0..3500 {
                rig.run(1)?;
                if !rig.pm.borrow().rail() {
                    break;
                }
            }
            assert!(!rig.pm.borrow().rail() && !rig.pm.borrow().power_cut);
            rig.usb_power(true, 3150);
            rig.machine.bus.periph.usb.connected = false;
            let mut resumed = false;
            for _ in 0..2000 {
                rig.run(1)?;
                let lit = rig.pm.borrow().rail();
                if resumed && !lit {
                    return Err("Stick repeated low-battery shutdown on a wall charger".into());
                }
                resumed |= lit;
            }
            assert!(resumed, "Wall power did not resume gameplay");
            return Ok(());
        }
        for _ in 0..140 {
            if rig.frame().iter().any(|&pixel| pixel != 0) {
                break;
            }
            rig.run(200)?;
        }
        rig.snapshot(&output, "home")?;
        if !rig.frame().iter().any(|&color| color != 0) || rig.panel.borrow().premature {
            return Err(format!("No home at {:.3}s, PM={}, IMU={}, SPI pixels={}, backlight={:?}, i2c={:?}, app={:?}. {}", rig.machine.seconds(), rig.pm.borrow().rail(), rig.imu.borrow().config_bytes, rig.panel.borrow().lcd.pixels_written, rig.machine.bus.pwm_output(38), rig.machine.bus.periph.i2c[1].irq(), rig.machine.bus.reset_cause(), rig.machine.bus.report()).into());
        }
        if journey == "wake-audio" {
            rig.run(65000)?;
            if rig.pm.borrow().rail() { return Err("Screen did not sleep".into()); }
            rig.press("front")?;
            rig.run(500)?;
            if rig.pm.borrow().amp_on() { return Err("Silent wake kept the amplifier powered".into()); }
            if rig.pm.borrow().codec_unpowered_accesses != 0 {
                return Err("Codec accessed before L3B settled".into());
            }
            speaker::sequence(&mut rig, &output)?;
            return Ok(());
        }
        if journey == "muted-input" {
            for _ in 0..4 { rig.press("side")?; rig.press("power")?; }
            if rig.pm.borrow().amp_on() || !rig.machine.bus.periph.i2s0.pcm.is_empty() {
                return Err("Muted input powered the amplifier or started I2S".into());
            }
            return Ok(());
        }
        if journey == "sound-and-colors" {
            rig.run(200)?;
            speaker::sequence(&mut rig, &output)?;
            // The menu sounds paused motion before the IMU could be initialized.
            assert_eq!(rig.imu.borrow().config_bytes, 0);
            rig.imu.borrow_mut().chip_id = 0x24;
            rig.run(2500)?;
            if rig.imu.borrow().status != 1 || !rig.imu.borrow().accelerometer {
                return Err("Step sensing did not recover after the menu sounds".into());
            }
            rig.open_settings()?;
            rig.press("side")?;
            rig.press("side")?;
            for _ in 0..5 {
                rig.center()?;
            }
            // The game artwork exercises all four shades on the physical LCD.
            let amber = [0xf715, 0xd612, 0xac8d, 0x7200];
            for orientation in 0..2 {
                if orientation == 1 {
                    rig.open_settings()?;
                    rig.press("side")?; // Orientation.
                    rig.center()?;
                    rig.press("side")?; // Palette.
                }
                rig.press("side")?; // Sound.
                rig.press("side")?; // Back to game.
                rig.center()?;
                let frame = rig.frame();
                if amber.iter().any(|color| !frame.contains(color))
                    || frame.iter().any(|color| !amber.contains(color))
                {
                    return Err(format!(
                        "Amber's physical RGB output is wrong in rotation {orientation}"
                    )
                    .into());
                }
                rig.snapshot(&output, &format!("amber-{orientation}"))?;
            }
            return Ok(());
        }
        if journey == "sleep-wake" {
            rig.usb_power(false, 3910);
            let asleep = *rig.machine.symbols.iter()
                .find(|(_, name)| name.as_str() == "screen_asleep")
                .ok_or("Missing screen state")?.0;
            for (key, delay_ms) in [("front", 0), ("side", 1), ("front", 4), ("side", 250)] {
                rig.run(65000)?;
                if rig.pm.borrow().rail() || rig.pm.borrow().watchdog_at.is_none() {
                    return Err("Screen sleep left the rail on or watchdog disabled".into());
                }
                // Interrupt a fresh sleep at several points, including before
                // the normal flash-ready delay has elapsed.
                let entries = rig.machine.bus.sleep_entries;
                for _ in 0..5000 {
                    rig.run(1)?;
                    if rig.machine.bus.sleep_entries > entries && rig.machine.bus.sleeping { break; }
                }
                if !rig.machine.bus.sleeping { return Err("No fresh sleep for button wake".into()); }
                rig.run(delay_ms)?;
                rig.switch(key, true);
                rig.run(30)?;
                rig.switch(key, false);
                rig.run(50)?;
                if rig.machine.bus.read8(asleep).map_err(|e| format!("{e:?}"))? != 0 {
                    return Err(format!("{key} did not wake the sleeping game").into());
                }
                rig.run(400)?; // Panel reset/sleep-out settling follows logical wake.
                if rig.frame().iter().all(|&pixel| pixel == 0) {
                    return Err(format!("{key} woke the game but not the display").into());
                }
            }
            rig.run(65000)?;
            rig.usb_power(true, 3910);
            // Cable power precedes enumeration. Idle source checks detect it
            // within 30 seconds; a face-button wake refreshes it immediately.
            rig.machine.bus.periph.usb.connected = false;
            rig.run(31000)?;
            if rig.machine.bus.sleeping {
                return Err("Cable power was not detected at the idle source deadline".into());
            }
            rig.machine.bus.periph.usb.connected = true;
            rig.run(65000)?;
            if rig.machine.reboots != 0 {
                return Err("Button or cable wake caused an unexpected restart".into());
            }
            rig.connect_downloader_over_usb()?;
            recovery::sync(&mut rig)?;
            recovery::restart(&mut rig)?;
            rig.snapshot(&output, "usb-recovered")?;
            return Ok(());
        }
        if journey == "connect-noise" {
            let link = *rig.machine.symbols.iter()
                .find(|(_, name)| name.as_str() == "eeprom_owner")
                .ok_or("Missing link state")?.0;
            rig.center()?;
            rig.run(1000)?;
            rig.center()?;
            let start = rig.machine.bus.cycles();
            let mut finished = false;
            for _ in 0..225 {
                let at = rig.machine.bus.cycles() + CYCLES_PER_MS;
                // Complete, non-protocol noise bytes less than one turn apart.
                rig.optics.borrow_mut().illuminate(&[0x00], at);
                rig.run(20)?;
                if rig.machine.bus.read8(link).map_err(|e| format!("{e:?}"))? == 0 {
                    if rig.machine.bus.cycles() - start < 500 * CYCLES_PER_MS {
                        return Err("A noisy burst killed discovery before its retry budget".into());
                    }
                    finished = true;
                    break;
                }
            }
            if !finished {
                return Err("Noise kept Connect alive beyond its discovery budget".into());
            }
            rig.press("side")?; // Dismiss the result.
            rig.center()?;
            rig.run(1000)?;
            rig.center()?;
            if rig.machine.bus.read8(link).map_err(|e| format!("{e:?}"))? == 0 {
                return Err("Connect could not reopen after a noisy attempt".into());
            }
            rig.run(4500)?;
            if rig.machine.bus.read8(link).map_err(|e| format!("{e:?}"))? != 0 {
                return Err("Quiet Connect did not finish after retrying in the same boot".into());
            }
            return Ok(());
        }
        if journey == "settings-focus" {
            let state = *rig
                .machine
                .symbols
                .iter()
                .find(|(_, name)| name.as_str() == "g_state")
                .ok_or("Missing game state")?
                .0;
            // RuntimeState.view: the current Nintendo screen, not host overlay state.
            rig.press("power")?;
            rig.press("power")?;
            let before = rig
                .machine
                .bus
                .read8(state + 49)
                .map_err(|e| format!("{e:?}"))?;
            for phase in 0..8 {
                rig.open_settings()?;
                for _ in 0..4 {
                    rig.press("side")?;
                }
                rig.run(phase * 8)?;
                rig.center()?;
                let after = rig
                    .machine
                    .bus
                    .read8(state + 49)
                    .map_err(|e| format!("{e:?}"))?;
                if before != after {
                    return Err(format!(
                        "Closing Settings activated game screen {after} from {before}"
                    )
                    .into());
                }
            }
            return Ok(());
        }
        if journey == "stationary" {
            let state = *rig
                .machine
                .symbols
                .iter()
                .find(|(_, name)| name.as_str() == "g_state")
                .ok_or("Missing game state")?
                .0;
            let jitter = [-15, 10, -5, 20, -20, 5, 15, -10];
            for rest in [
                [0, 0, 16384],
                [128, -128, 16384],
                [256, -256, 16380],
                [8192, -8192, 11585],
            ] {
                rig.imu.borrow_mut().sample = rest;
                rig.run(8000)?; // Settle the game's complete motion window after changing pose.
                let before = rig
                    .machine
                    .bus
                    .read32(state)
                    .map_err(|e| format!("{e:?}"))?;
                // Four complete 64-sample FFT windows at 16 Hz, with 100 Hz sensor noise.
                for sample in 0..1600 {
                    rig.imu.borrow_mut().sample = [
                        rest[0] + jitter[sample % 8],
                        rest[1] + jitter[(sample * 3 + 1) % 8],
                        rest[2] + jitter[(sample * 5 + 2) % 8],
                    ];
                    rig.run(10)?;
                }
                let after = rig
                    .machine
                    .bus
                    .read32(state)
                    .map_err(|e| format!("{e:?}"))?;
                if before != after {
                    return Err(format!(
                        "Stationary noise at {rest:?} credited {} steps",
                        after - before
                    )
                    .into());
                }
            }
            return Ok(());
        }
        if journey == "gameplay" {
            return gameplay::run(&mut rig, &output);
        }
        if journey == "inventory" {
            return gameplay::inventory(&mut rig, &output);
        }
        if journey == "first-boot" {
            return Ok(());
        }
        if journey == "low-battery-audio" {
            rig.press("power")?;
            rig.press("power")?;
            rig.run(3200)?; // Let the amplifier cool before measuring a cold note.
            speaker::observe(&mut rig);
            let peak = speaker::chirp(&mut rig, &output)?;
            if peak >= 1000.0 {
                return Err("The chirp exceeded its low-battery gain budget".into());
            }
            rig.run_speaker(600)?;
            if rig.pm.borrow().amp_on() {
                return Err("Speaker stayed powered after the chirp".into());
            }
            return Ok(());
        }
        if journey == "power-recovery" {
            let reads = rig.pm.borrow().key_reads;
            rig.run(1000)?;
            if rig.pm.borrow().key_reads - reads > 18 {
                return Err("Idle Power sampling exceeded the game tick rate".into());
            }
            let game = rig.frame();
            rig.switch("power", true);
            rig.run(1700)?;
            let release_prompt = rig.frame();
            if release_prompt == game || rig.machine.reboots != 0 {
                return Err("A Power hold did not reach Settings before recovery".into());
            }
            rig.run(2600)?;
            rig.switch("power", false);
            rig.run(600)?;
            recovery::sync(&mut rig)?;
            let resets = rig.machine.reboots;
            rig.press("power")?;
            rig.run(1200)?;
            if rig.machine.reboots != resets + 1 || rig.frame().iter().all(|&pixel| pixel == 0) {
                return Err("A short Power press did not leave download mode".into());
            }

            // Lose the application and startup image while Power is held.
            // A hardware recovery gesture must work even with both damaged.
            rig.switch("power", true);
            rig.run(1700)?;
            rig.machine.bus.flash[0] = 0;
            rig.machine.bus.flash[APP] = 0;
            rig.run(2600)?;
            rig.switch("power", false);
            rig.run(600)?;
            let bootloader = fs::read(firmware.join("bootloader/bootloader.bin"))?;
            recovery::repair(&mut rig, &[(0, &bootloader), (APP, &app)])?;
            rig.snapshot(&output, "recovered")?;
            return Ok(());
        }
        if journey == "watchdog-loop" {
            for _ in 0..3 {
                rig.stall_until_watchdog()?;
                if rig.frame().iter().all(|&pixel| pixel == 0)
                    || rig.pm.borrow().watchdog_at.is_none()
                {
                    return Err(
                        "Watchdog restart did not return to a protected, playable app".into(),
                    );
                }
            }
            rig.usb_power(true, 3910);
            rig.connect_downloader_over_usb()?;
            recovery::sync(&mut rig)?;
            recovery::restart(&mut rig)?;
            rig.snapshot(&output, "recovered")?;
            return Ok(());
        }
        if journey == "pocket-walk" {
            rig.run(61_000)?;
            let walk_budget = energy::Sample::take(&rig);
            let key_reads = rig.pm.borrow().key_reads;
            let pm_transactions = rig.pm.borrow().i2c_transactions;
            let source_reads = rig.pm.borrow().source_reads;
            let state = *rig
                .machine
                .symbols
                .iter()
                .find(|(_, n)| n.as_str() == "g_state")
                .ok_or("Missing state")?
                .0;
            let eeprom = *rig
                .machine
                .symbols
                .iter()
                .find(|(_, n)| n.as_str() == "eeprom")
                .ok_or("Missing EEPROM")?
                .0;
            let before_steps = rig
                .machine
                .bus
                .read32(state)
                .map_err(|e| format!("{e:?}"))?;
            rig.walk(72)?;
            let walk_budget = walk_budget.finish(&rig, "walk")?;
            // Compare completed motion, not a live counter whose last FIFO
            // window and paced step credit may still be pending at second 72.
            rig.run(8000)?;
            let steps = rig
                .machine
                .bus
                .read32(state)
                .map_err(|e| format!("{e:?}"))?;
            let daily = rig
                .machine
                .bus
                .read32(state + 28)
                .map_err(|e| format!("{e:?}"))?;
            let history = rig
                .machine
                .bus
                .read32(eeprom + 0xcef0)
                .map_err(|e| format!("{e:?}"))?
                .swap_bytes();
            fs::write(
                output.join("motion.csv"),
                format!(
                    "steps,daily,yesterday\n{},{daily},{history}\n",
                    steps - before_steps
                ),
            )?;
            if stickwalker_e2e::knobs::var_os("STICK_WALK_TRACE").is_none() && !(120..=152).contains(&(steps - before_steps)) {
                return Err(format!(
                    "72 seconds of walking credited {} steps",
                    steps - before_steps
                )
                .into());
            }
            if stickwalker_e2e::knobs::var_os("STICK_MOTION_COMPARE").is_some() { return Ok(()); }
            if rig.pm.borrow().key_reads != key_reads {
                return Err("Sleeping walker polled the Power button".into());
            }
            rig.imu.borrow_mut().sample = [0, 0, 16384];
            let rest_budget = energy::Sample::take(&rig);
            rig.pm.borrow_mut().longest_key_gap = 0;
            rig.run(40_000)?;
            let steady_rest = energy::Sample::take(&rig);
            rig.run(60_000)?;
            if rig.pm.borrow().key_reads != key_reads {
                return Err("Resting walker polled the Power button".into());
            }
            if rig.machine.reboots != 0 {
                return Err("The walker rebooted while resting in a pocket".into());
            }
            let rest_budget = rest_budget.finish(&rig, "still-after-walk")?;
            let steady_rest = steady_rest.finish(&rig, "rest")?;
            fs::write(
                output.join("residency.csv"),
                format!("{}{}{}{}", energy::HEADER, walk_budget.row, rest_budget.row, steady_rest.row),
            )?;
            println!(
                "Pocket: {} wakes, {:.2}% awake, {:.2}..{:.2} mA components (board overhead excluded)",
                walk_budget.wakes,
                walk_budget.active_fraction * 100.0,
                walk_budget.low_ma,
                walk_budget.high_ma
            );
            if stickwalker_e2e::knobs::var_os("STICK_POWER_BASELINE").is_none()
                && (walk_budget.wakes > 25
                    || walk_budget.active_fraction > 0.013
                    || walk_budget.memory_off_fraction < 0.97
                    || steady_rest.memory_off_fraction < 0.97
                    || rest_budget.wakes > 90)
            {
                return Err(
                    "Pocket workload exceeded its wake or CPU budget; see residency.csv".into(),
                );
            }
            // Each VBUS read uses two STARTs and is spaced at least 1.5 s apart.
            // Voltage and watchdog still get only eight three-START rounds in 180 s.
            let cable_checks = rig.pm.borrow().source_reads - source_reads;
            if cable_checks > 121 ||
                rig.pm.borrow().i2c_transactions - pm_transactions > 2 * cable_checks + 24 {
                return Err(
                    "Pocket walk/rest performed excessive total PM1 I2C transactions".into(),
                );
            }
            rig.snapshot(&output, "pocket")?;
            if rig.pm.borrow().rail()
                || !rig.frame().iter().all(|&p| p == 0)
                || rig.machine.bus.sleep_cycles == 0
            {
                return Err("Pocket walk did not use screen-off sleep".into());
            }
            rig.press("power")?;
            if !rig.frame().iter().all(|&p| p == 0) {
                return Err("Power unexpectedly woke the sleeping screen".into());
            }
            // Pick up the resting walker before walking. A pure 1.86 Hz sine
            // aliases below Nintendo's 1 Hz activity threshold at some phases.
            rig.imu.borrow_mut().sample = [8192, 0, 14189];
            rig.run(1500)?;
            rig.walk(16)?;
            // Inject an unserviced sensor backlog. Stalling the whole CPU here
            // would instead exercise the interrupt watchdog's earlier reset.
            if stickwalker_e2e::knobs::var_os("STICK_POWER_BASELINE").is_none() {
                let now = rig.machine.bus.cycles();
                {
                    let mut imu = rig.imu.borrow_mut();
                    imu.available_at = (now - 20000 * CYCLES_PER_MS) / imu.period() * imu.period();
                    imu.advance(now);
                }
                rig.run(4100)?;
                if rig.imu.borrow().fifo.len() >= 2046 || rig.machine.reboots != 0 {
                    return Err("Full sensor FIFO did not recover in the same boot".into());
                }
            }
            rig.walk(16)?;
            for _ in 0..400 {
                if rig.machine.bus.sleeping { break; }
                rig.run(1)?;
            }
            if !rig.machine.bus.sleeping { return Err("Walking CPU did not return to sleep".into()); }
            let before = rig
                .machine
                .bus
                .read32(state)
                .map_err(|e| format!("{e:?}"))?;
            for sample in 0..250 {
                let phase = sample as f64 * std::f64::consts::TAU * 1.86 / 100.0;
                rig.imu.borrow_mut().sample = [
                    (2700.0 * phase.sin()) as i16,
                    (5300.0 * phase.cos()) as i16,
                    16384 + (3600.0 * phase.sin()) as i16,
                ];
                rig.run(10)?;
            }
            rig.switch("front", true);
            for _ in 0..400 {
                rig.run(1)?;
                if rig.frame().iter().any(|&p| p != 0) {
                    break;
                }
            }
            let shown = rig
                .machine
                .bus
                .read32(state)
                .map_err(|e| format!("{e:?}"))?;
            if shown < before + 3 || rig.frame().iter().all(|&p| p == 0) {
                return Err(format!(
                    "First wake frame omitted paced pocket steps ({before} -> {shown})"
                )
                .into());
            }
            rig.switch("front", false);
            rig.run(400)?;
            rig.snapshot(&output, "wake")?;
            if rig.frame().iter().all(|&p| p == 0) {
                return Err("Front did not wake the screen from the pocket walk".into());
            }
            let reads = rig.pm.borrow().key_reads;
            rig.pm.borrow_mut().longest_key_gap = 0;
            rig.run(1000)?;
            if !(15..=18).contains(&(rig.pm.borrow().key_reads - reads))
                || rig.pm.borrow().longest_key_gap > 80 * CYCLES_PER_MS
            {
                return Err("Awake Power sampling did not follow the game tick rate".into());
            }
            let game = rig.frame();
            rig.switch("power", true);
            rig.run(1650)?;
            rig.switch("power", false);
            rig.run(300)?;
            rig.snapshot(&output, "fresh-hold")?;
            if game == rig.frame() {
                return Err("Fresh Power hold did not open Settings".into());
            }
            let before_restart = rig.machine.bus.read32(state).map_err(|e| format!("{e:?}"))?;
            for _ in 0..4 { rig.press("side")?; }
            rig.center()?; // Return to the expedition.
            management::request(&mut rig, host::protocol::PREPARE, &[])?;
            rig.machine.reboot();
            rig.run(1800)?;
            let after_restart = rig.machine.bus.read32(state).map_err(|e| format!("{e:?}"))?;
            if rig.machine.reboots != 1 || after_restart < before_restart {
                return Err("Pocket steps did not survive the requested restart".into());
            }
            return Ok(());
        }
        if matches!(journey, "connect" | "pair" | "send" | "return" | "gift" | "reset-all" | "reject" | "retail-peer") {
            let reboots_before_link = rig.machine.reboots;
            let story = stickwalker_e2e::knobs::var("STICK_CONNECTION").unwrap_or_default();
            let opened_addr = rig.symbol("opened")?;
            let link_address = *rig
                .machine
                .symbols
                .iter()
                .find(|(_, n)| n.as_str() == "eeprom_owner")
                .ok_or("Missing link state")?
                .0;
            if story == "retry" || story == "glitch" {
                let path = rig.optics.borrow().path;
                let eeprom = *rig.machine.symbols.iter()
                    .find(|(_, name)| name.as_str() == "eeprom").ok_or("Missing EEPROM")?.0;
                let ownership = rig.machine.bus.read8(eeprom + 0x148)
                    .map_err(|e| format!("{e:?}"))? & 3;
                if story == "retry" {
                    // The DS is on the wrong screen or still out of view. Let
                    // discovery expire, then retry without rebooting the Stick.
                    rig.optics.borrow_mut().aligned_after = u64::MAX;
                } else {
                    rig.optics.borrow_mut().drop_frame_pulse = Some(30);
                }
                rig.center()?;
                rig.run(1000)?;
                rig.machine
                    .bus
                    .set_watch_sram_range(receiver_addr, receiver_addr + 98_432);
                rig.optics.borrow_mut().timed = true;
                rig.center()?;
                for _ in 0..180 {
                    rig.run(25)?;
                    if rig
                        .machine
                        .bus
                        .read8(link_address)
                        .map_err(|e| format!("{e:?}"))?
                        == 0
                    {
                        break;
                    }
                }
                if rig
                    .machine
                    .bus
                    .read8(link_address)
                    .map_err(|e| format!("{e:?}"))?
                    != 0
                    || rig.machine.reboots != reboots_before_link
                {
                    return Err("Failed attempt did not return without reboot".into());
                }
                rig.optics.borrow_mut().set_timed(false);
                rig.machine.bus.set_watch_sram_range(0, 0);
                if story == "retry" && rig.optics.borrow().missed_probes == 0 {
                    return Err("No-peer attempt never sent a discovery probe".into());
                }
                if story == "glitch" && rig.optics.borrow().replies.len() <= 30 {
                    return Err("Glitch attempt never reached the selected burst".into());
                }
                if rig.optics.borrow().peer.as_ref().unwrap().result == 15 ||
                    rig.machine.bus.read8(eeprom + 0x148).map_err(|e| format!("{e:?}"))? & 3 != ownership {
                    return Err("Failed attempt changed Pokemon ownership".into());
                }
                // A new DS attempt uses a fresh real protocol engine, while the Stick stays running.
                let status = fs::read(stickwalker_e2e::knobs::var("STICK_PEER_EEPROM")?)?;
                let course = stickwalker_e2e::knobs::var("STICK_COURSE_EEPROM")
                    .ok()
                    .map(fs::read)
                    .transpose()?;
                let peer = peer::Peer::open(
                    if journey == "send" { "put" } else { "back" },
                    &status,
                    course
                        .as_ref()
                        .filter(|_| journey == "send")
                        .map(|c| &c[0x8f00..0x8f00 + 10430]),
                )?;
                {
                    let mut o = rig.optics.borrow_mut();
                    o.peer = Some(peer);
                    o.path = path;
                    o.aligned_after = 0;
                    o.drop_frame_pulse = None;
                    o.missed = None;
                }
                gameplay::dismiss_ir_result(&mut rig)?;
            }
            if story == "delayed" {
                rig.optics.borrow_mut().lose_shutdown = true;
                rig.optics.borrow_mut().aligned_after =
                    rig.machine.bus.cycles() + 2300 * CYCLES_PER_MS;
            }
            if story == "hot" {
                // Unpaired discovery traffic while the independently-clocked HGSS engine waits.
                let mut o = rig.optics.borrow_mut();
                o.startup_interference = true;
                let start = rig.machine.bus.cycles() + 1400 * CYCLES_PER_MS;
                for i in 0..500 {
                    o.illuminate(&[0xfc ^ 0xaa], start + i * CYCLES_PER_MS);
                }
            }
            if journey == "pair" {
                // An unregistered walker enters Connect on the very first Center press.
                rig.machine
                    .bus
                    .set_watch_sram_range(receiver_addr, receiver_addr + 98_432);
                rig.optics.borrow_mut().timed = true;
            }
            if journey == "retail-peer" && stickwalker_e2e::knobs::var_os("STICK_UPSTREAM_PEER").is_some() {
                // The walker's owner opens its connect screen as the Stick's presses Connect.
                let image = fs::read(stickwalker_e2e::knobs::var("STICK_PEER_EEPROM")?)?;
                let options = upstream_walker::Options {
                    ppm: f64::from(rig.optics.borrow().clock_skew_ppm),
                    random_state: 0x5eed_0000 ^ stickwalker_e2e::knobs::var("STICK_SEED").ok().and_then(|v| v.parse().ok()).unwrap_or(1u32),
                    daily_steps: 4321,
                    hour_steps: 321,
                    begin: rig.machine.bus.cycles(),
                    slow_eeprom: stickwalker_e2e::knobs::var_os("STICK_SLOW_PEER_EEPROM").is_some(),
                    states_per_block: stickwalker_e2e::knobs::var("STICK_UPSTREAM_STATES").ok().and_then(|v| v.parse().ok()).unwrap_or(0.0),
                };
                let walker = upstream_walker::UpstreamWalker::open(&image, &options)?;
                let mut o = rig.optics.borrow_mut();
                o.peer = None;
                o.upstream = Some(walker);
                drop(o);
                rig.machine.bus.periph.rmt.stream_symbols = true;
            }
            rig.center()?;
            rig.run(1000)?;
            if let Some(ua) = startup_ambient_ua {
                let now = rig.machine.bus.cycles();
                let mut o = rig.optics.borrow_mut();
                o.startup_ambient_ua = Some(ua);
                // Press Connect under startup lighting, aim ~250 ms later, align at 320 ms.
                o.startup_ambient_until = now + 250 * CYCLES_PER_MS;
                o.aligned_after = o.aligned_after.max(now + 320 * CYCLES_PER_MS);
            }
            if aim_delay_ms > 0 {
                let now = rig.machine.bus.cycles();
                let mut o = rig.optics.borrow_mut();
                o.aligned_after = o.aligned_after.max(now + aim_delay_ms * CYCLES_PER_MS);
            }
            rig.machine
                .bus
                .set_watch_sram_range(receiver_addr, receiver_addr + 98_432);
            rig.optics.borrow_mut().timed = true;
            let mut trace_busy_sent = false;
            let mut trace_busy_checked = false;
            let mut usb_rx_dec = host::protocol::Decoder::default();
            if aim_delay_ms >= 300 {
                // Match rig.center() (200 ms press + 180 ms release) while injecting
                // MANAGE_TRACE as soon as OWNER_IR activates so it lands before the
                // first 250 ms discovery-window USB poll regardless of timing jitter.
                rig.switch("front", true);
                for _ in 0..8 {
                    rig.run(25)?;
                    if !trace_busy_sent && rig.machine.bus.read8(link_address).unwrap_or(0) == 1 {
                        rig.machine.bus.serial_input(&host::protocol::frame(
                            host::protocol::TRACE,
                            0x4242,
                            &[],
                        ));
                        trace_busy_sent = true;
                    }
                }
                rig.switch("front", false);
                rig.run(180)?;
            } else {
                rig.center()?;
            }
            let mut unplug = stickwalker_e2e::knobs::var_os("STICK_UNPLUG_ON_SEND").is_some();
            let expect_unplug = unplug;
            let mut plug = stickwalker_e2e::knobs::var_os("STICK_PLUG_ON_SEND").is_some();
            let usb_poll = stickwalker_e2e::knobs::var_os("STICK_USB_POLL_DURING_IR").is_some();
            let expect_link_loss = stickwalker_e2e::knobs::var_os("STICK_DROP_PULSE_IN_REPLY").is_some();
            let lose_reply = rig.optics.borrow().lose_commit_reply;
            let mut last_tx_count = 0;
            let mut quiet_slices = 0;
            for turn in 0..800 {
                let owner_is_ir = rig.machine.bus.read8(link_address).unwrap_or(0) == 1;
                if usb_poll && turn % 4 == 0 {
                    // Simulate Desktop app polling MANAGE_STATUS over USB every ~100 ms during IR.
                    rig.machine
                        .bus
                        .serial_input(&host::protocol::frame(host::protocol::STATUS, turn as u16, &[]));
                }
                if (usb_poll || aim_delay_ms >= 300) && owner_is_ir && !trace_busy_sent {
                    // While OWNER_IR is active, MANAGE_TRACE must reject with MANAGE_BUSY (1).
                    rig.machine.bus.serial_input(&host::protocol::frame(
                        host::protocol::TRACE,
                        0x4242,
                        &[],
                    ));
                    trace_busy_sent = true;
                }
                rig.run(25)?;
                if trace_busy_sent && !trace_busy_checked {
                    let still_ir = rig.machine.bus.read8(link_address).unwrap_or(0) == 1;
                    for b in std::mem::take(&mut rig.machine.console.usb) {
                        if let Some(raw) = usb_rx_dec.push(b) {
                            if raw[3] == host::protocol::TRACE && raw[4..6] == 0x4242u16.to_le_bytes() {
                                if still_ir && raw[8] != 1 {
                                    return Err(format!(
                                        "MANAGE_TRACE during live IR returned {}, expected MANAGE_BUSY (1)",
                                        raw[8]
                                    ).into());
                                }
                                if raw[8] == 1 {
                                    trace_busy_checked = true;
                                }
                            }
                        }
                    }
                }
                if !story.is_empty() && turn % 40 == 0 {
                    eprintln!(
                        "{story} {journey}: {:.3}s, {} frames, peer {}",
                        rig.machine.seconds(),
                        rig.optics.borrow().sent.len(),
                        rig.optics.borrow().peer.as_ref().unwrap().result
                    );
                }
                if (!story.is_empty() || diode_fault != DiodeFault::None)
                    && rig
                        .machine
                        .bus
                        .read8(link_address)
                        .map_err(|e| format!("{e:?}"))?
                        == 0
                {
                    break;
                }
                let optics = rig.optics.borrow();
                if optics.power_cut
                    || optics.missed.is_some()
                    || (journey == "pair" && optics.peer.is_none() && optics.remaining() == 0)
                    || optics
                        .peer
                        .as_ref()
                        .is_some_and(|peer| peer.result > 1 && !peer.connected)
                    || optics.upstream.as_ref().is_some_and(|walker| walker.result().is_some())
                {
                    break;
                }
                if optics.sent.len() != last_tx_count {
                    last_tx_count = optics.sent.len();
                    quiet_slices = 0;
                } else {
                    quiet_slices += 1;
                }
                if plug && optics.replies.len() >= 20 {
                    drop(optics);
                    plug = false;
                    rig.usb_power(true, 3910);
                } else if unplug && optics.replies.len() >= 20 {
                    drop(optics);
                    unplug = false;
                    rig.usb_power(false, 3150);
                } else if expect_unplug && !unplug && rig.pm.borrow().power_cut {
                    break;
                } else if expect_link_loss
                    && optics.replies.len() > optics.drop_frame_pulse.unwrap()
                {
                    drop(optics);
                    rig.run(350)?;
                    break;
                } else if lose_reply && optics.lost_reply {
                    drop(optics);
                    rig.run(1800)?;
                    break;
                } else if quiet_slices >= 160 && last_tx_count > 0 && !expect_unplug {
                    break;
                }
            }
            rig.run(20)?;
            if rig.pm.borrow().boost_conflict {
                return Err("IR drove the boost output onto a supplied expansion rail".into());
            }
            let link = *rig
                .machine
                .symbols
                .iter()
                .find(|(_, name)| name.as_str() == "eeprom_owner")
                .ok_or("Missing firmware EEPROM owner")?
                .0;
            for _ in 0..if story.is_empty() { 1200 } else { 200 } {
                if rig.optics.borrow().timed
                    && rig.machine.bus.read8(opened_addr).is_ok_and(|v| v == 0)
                {
                    // IR sampler on CPU1 has stopped; exit quantum=1 before the post-IR flash commit.
                    rig.optics.borrow_mut().set_timed(false);
                    rig.machine.bus.set_watch_sram_range(0, 0);
                }
                if rig.optics.borrow().power_cut
                    || rig.pm.borrow().power_cut
                    || rig.machine.bus.read8(link).map_err(|e| format!("{e:?}"))? == 0
                {
                    break;
                }
                rig.run(25)?;
            }
            rig.optics.borrow_mut().set_timed(false);
            rig.machine.bus.set_watch_sram_range(0, 0);
            // Publication can cut power during the post-reply wait above.
            let power_cut = rig.optics.borrow().power_cut;
            if !power_cut && !rig.pm.borrow().power_cut
                && rig.machine.bus.read8(link).map_err(|e| format!("{e:?}"))? != 0
            {
                return Err("Communication did not finish within its completion deadline".into());
            }
            rig.run(if power_cut { 4500 } else { 600 })?;
            if !power_cut
                && !rig.pm.borrow().power_cut
                && rig.machine.reboots != reboots_before_link
            {
                return Err("An IR transfer rebooted instead of returning to the game".into());
            }
            if expect_unplug {
                if unplug
                    || !rig.pm.borrow().power_cut
                    || rig.pm.borrow().boost_on()
                    || !rig
                        .optics
                        .borrow()
                        .peer
                        .as_ref()
                        .is_some_and(|peer| peer.result == 15)
                {
                    return Err(
                        "USB removal did not preserve the accepted transfer before low-battery shutdown"
                            .into(),
                    );
                }
                rig.usb_power(true, 3150);
                rig.run(1800)?;
                if rig.machine.bus.sleeping || rig.frame().iter().all(|&pixel| pixel == 0) {
                    return Err("USB did not wake the walker after post-link shutdown".into());
                }
                rig.snapshot(&output, "result")?;
                return Ok(());
            }
            rig.snapshot(&output, "result")?;
            let optics = rig.optics.borrow();
            if optics.diode_fault != DiodeFault::None {
                let fault = optics.diode_fault;
                if !optics.sent.is_empty() {
                    return Err("Diode fault was not rejected before opening IR".into());
                }
                if optics.strong_drive_into_fault {
                    return Err("Firmware applied full drive strength into a diode fault".into());
                }
                if rig.pm.borrow().boost_on() {
                    return Err("IR boost rail stayed on after diode fault rejection".into());
                }
                drop(optics);
                let diode_addr = rig.symbol("diode")?;
                let icon = rig
                    .machine
                    .bus
                    .read8(diode_addr)
                    .map_err(|e| format!("{e:?}"))?;
                let expected = match fault {
                    DiodeFault::ShortGnd => 1u8, // DIODE_MISSING
                    DiodeFault::Reversed | DiodeFault::Short5V => 2u8, // DIODE_REVERSED
                    DiodeFault::None => 0u8,
                };
                if icon != expected {
                    return Err(format!("Diode fault icon was {icon}, expected {expected}").into());
                }
                if fault == DiodeFault::Reversed {
                    let raw = management::read_trace(&mut rig)?
                        .ok_or("Missing IR trace after diode fault rejection")?;
                    let parsed = host::trace::IrTrace::parse(&raw)?;
                    if parsed.header.diode_icon != 2
                        || parsed.header.snapshot_reason != host::trace::SnapshotReason::None
                        || !parsed.observations.is_empty()
                    {
                        return Err(format!(
                            "Unexpected diode-fault trace header: {:?}",
                            parsed.header
                        ).into());
                    }
                }
                return Ok(());
            }
            if journey == "reject" {
                let result = optics.peer.as_ref().map(|p| p.result);
                if result != Some(11) {
                    return Err(format!("HGSS reject journey ended with result {result:?}, expected 11").into());
                }
                drop(optics);
                if rig.machine.bus.read8(link_address).unwrap_or(1) != 0 {
                    return Err("HGSS rejection leaked OWNER_IR".into());
                }
                return Ok(());
            }
            if expect_nominal_tx && optics.last_tx_width_ticks != Some(130) {
                return Err(format!(
                    "Expected nominal 130-tick TX width after aiming delay, got {:?}",
                    optics.last_tx_width_ticks
                ).into());
            }
            if !story.is_empty() && optics.pad_stalls == 0 {
                return Err("Connection stress did not delay peripheral writes".into());
            }
            if optics.sent.is_empty() {
                return Err("Connect did not emit a frame".into());
            }
            if optics.power_cut {
                if rig.machine.reboots == 0 || !rig.frame().iter().any(|&pixel| pixel != 0) {
                    return Err("The interrupted transfer did not reboot to the walker".into());
                }
                return Ok(());
            }
            if expect_link_loss {
                if !optics.dropped_pulse {
                    return Err("STICK_DROP_PULSE_IN_REPLY never dropped a reply pulse".into());
                }
                if optics.peer.as_ref().is_some_and(|peer| peer.result == 15)
                    || rig.pm.borrow().registers[6] & 8 != 0
                {
                    return Err("The corrupted transfer did not terminate safely".into());
                }
                drop(optics);
                let raw = management::read_trace(&mut rig)?
                    .ok_or("Missing IR trace after corrupted link")?;
                let parsed = host::trace::IrTrace::parse(&raw)?;
                if parsed.observations.is_empty()
                    || parsed.events.len() < 3
                    || parsed.header.snapshot_reason != host::trace::SnapshotReason::Error
                    || parsed.header.decoder_state_size == 0
                    || !parsed
                        .events
                        .iter()
                        .any(|e| e.kind == host::trace::EventKind::RxError)
                {
                    return Err(format!(
                        "Corrupted-link IR trace missing error snapshot/checkpoint: reason={:?} state={} obs={} events={}",
                        parsed.header.snapshot_reason,
                        parsed.header.decoder_state_size,
                        parsed.observations.len(),
                        parsed.events.len()
                    )
                    .into());
                }
                fs::write(output.join("error.swtrace"), &raw)?;
                if let (Some((&gw, _)), Some(rx_pkt)) = (
                    rig.machine.symbols.iter().find(|(_, n)| n.as_str() == "g_work"),
                    parsed
                        .events
                        .iter()
                        .rev()
                        .find(|e| e.kind == host::trace::EventKind::RxPacket),
                ) {
                    let pkt_len = usize::from(rx_pkt.b);
                    let mut live_pkt = vec![0u8; pkt_len];
                    for (i, b) in live_pkt.iter_mut().enumerate() {
                        *b = rig.machine.bus.read8(gw + 232 + i as u32).unwrap_or(0);
                    }
                    fs::write(output.join("live_damaged_pkt.bin"), &live_pkt)?;
                }
                return Ok(());
            }
            if lose_reply {
                if !optics.lost_reply || optics.peer.as_ref().is_some_and(|peer| peer.result == 15)
                {
                    return Err("HGSS acknowledged a send whose commit reply was lost".into());
                }
                return Ok(());
            }
            if optics.drop_ir_ack_once && !optics.dropped_ir_ack {
                return Err("STICK_DROP_IR_ACK never dropped an 8-byte IR_ACK packet".into());
            }
            if optics.cut.is_some() {
                return Err("The requested power cut was never reached".into());
            }
            if let Some(walker) = &optics.upstream {
                // The walker ends a friend exchange with IR_RESULT_NONE and PEER_START.
                let result = walker.result();
                if result != Some((0, upstream_walker::IR_CMD_PEER_START)) || optics.missed.is_some() {
                    return Err(format!(
                        "Upstream walker ended with {result:?} (want Some((0, 22))), {} Stick frames, {} walker frames, {} collided bytes, {} SCI3 overruns, missed {:?}",
                        optics.sent.len(),
                        optics.replies.len(),
                        optics.upstream_collisions,
                        walker.overruns(),
                        optics.missed
                    ).into());
                }
            }
            if let Some(peer) = &optics.peer {
                if peer.result != 15 || optics.missed.is_some() {
                    let result = peer.result;
                    let frames = optics.sent.len();
                    let missed = optics.missed.clone();
                    drop(optics);
                    let mut diag = String::new();
                    if let Some((&dec, _)) = rig.machine.symbols.iter().find(|(_, n)| n.as_str() == "decoder") {
                        let r_bg = rig.machine.bus.read32(dec + 4).unwrap_or(0) as i32;
                        let q_v = rig.machine.bus.read32(dec + 8).unwrap_or(0) as i32;
                        let r_i = rig.machine.bus.read32(dec + 12).unwrap_or(0) as i32;
                        diag.push_str(&format!(" r_bg={r_bg} qv={q_v} ri={r_i}"));
                    }
                    if let Some((&dmg, _)) = rig.machine.symbols.iter().find(|(_, n)| n.as_str() == "link_damaged") {
                        let d = rig.machine.bus.read16(dmg).unwrap_or(0);
                        diag.push_str(&format!(" damaged={d}"));
                    }
                    if let Some((&pkts, _)) = rig.machine.symbols.iter().find(|(_, n)| n.as_str() == "link_packets") {
                        let p = rig.machine.bus.read16(pkts).unwrap_or(0);
                        diag.push_str(&format!(" packets={p}"));
                    }
                    if let Some((&rx, _)) = rig.machine.symbols.iter().find(|(_, n)| n.as_str() == "receiver") {
                        let ovf = rig.machine.bus.read32(rx + 32).unwrap_or(0);
                        let wc = rig.machine.bus.read32(rx + 12).unwrap_or(0);
                        let rc = rig.machine.bus.read32(rx + 16).unwrap_or(0);
                        diag.push_str(&format!(" ovf={ovf} wc={wc} rc={rc}"));
                    }
                    if let Some((&fe, _)) = rig.machine.symbols.iter().find(|(_, n)| n.as_str() == "session_framing_errors") {
                        let f = rig.machine.bus.read16(fe).unwrap_or(0);
                        diag.push_str(&format!(" fe={f}"));
                    }
                    if let Some((&gw, _)) = rig.machine.symbols.iter().find(|(_, n)| n.as_str() == "g_work") {
                        let mut head = [0u8; 16];
                        for (i, b) in head.iter_mut().enumerate() {
                            *b = rig.machine.bus.read8(gw + 232 + i as u32).unwrap_or(0);
                        }
                        diag.push_str(&format!(" pkt={:02x?}", head));
                    }
                    if let Some((_, rep)) = rig.optics.borrow().replies.last() {
                        let exp: Vec<u8> = rep.iter().take(16).map(|b| b ^ 0xaa).collect();
                        diag.push_str(&format!(" exp_len={} exp={:02x?}", rep.len(), exp));
                    }
                    if let Ok(Some(raw_trace)) = management::read_trace(&mut rig) {
                        let _ = fs::write(output.join("failed.swtrace"), &raw_trace);
                    }
                    return Err(format!(
                        "HGSS {journey} ended with result {result} after {frames} frames.{diag} {missed:?}"
                    )
                    .into());
                }
            }
            if story == "delayed" && (optics.missed_probes == 0 || !optics.lost_shutdown) {
                return Err("Delayed alignment or lost final shutdown was not exercised".into());
            }
            if optics.corrupt_before_commit && !optics.injected_corrupt_commit {
                return Err("Pre-commit corrupt burst was never injected".into());
            }
            drop(optics);
            let receiver_addr = rig.symbol("receiver")?;
            let overflow_turn = rig
                .machine
                .bus
                .read32(receiver_addr + 32)
                .map_err(|e| format!("{e:?}"))?;
            // The ring's high-water mark: a pass says nothing of how near CPU0 came.
            if let Ok(addr) = rig.symbol("session_ring_peak") {
                if let Ok(peak) = rig.machine.bus.read32(addr) {
                    println!("IR ring peak {peak} of {} ({:.0}%)", 1u32 << 13, f64::from(peak) * 100.0 / 8192.0);
                }
            }
            if overflow_turn != 0 {
                return Err(format!("IR ring overflowed during {journey} (turn {overflow_turn})").into());
            }
            if rig.machine.bus.unfenced_gpio5_recharges != 0 {
                return Err(format!(
                    "Detected {} unfenced GPIO5 recharge write(s) (missing memw after W1TS)",
                    rig.machine.bus.unfenced_gpio5_recharges
                ).into());
            }
            if aim_delay_ms >= 300 && !trace_busy_checked {
                return Err("MANAGE_TRACE BUSY rejection during active IR discovery was not observed".into());
            }
            if stickwalker_e2e::knobs::var_os("STICK_VERIFY_TRACE").is_some() {
                let raw = management::read_trace(&mut rig)?
                    .ok_or("Missing IR trace after completed link")?;
                let parsed = host::trace::IrTrace::parse(&raw)?;
                if parsed.header.link_result != 0
                    || parsed.header.link_packets == 0
                    || parsed.observations.is_empty()
                    || parsed.header.decoder_state_size == 0
                    || !parsed.events.iter().any(|e| e.kind == host::trace::EventKind::Open)
                    || !parsed.events.iter().any(|e| e.kind == host::trace::EventKind::Tx)
                    || !parsed.events.iter().any(|e| e.kind == host::trace::EventKind::RxPacket)
                    || !parsed.events.iter().any(|e| e.kind == host::trace::EventKind::Close)
                {
                    return Err(format!(
                        "Incomplete IR trace after {journey}: header={:?} events={} obs={}",
                        parsed.header,
                        parsed.events.len(),
                        parsed.observations.len()
                    ).into());
                }
                fs::write(output.join("ir.swtrace"), &raw)?;
            }
            if rig.optics.borrow().coalesced_recharges != 0 {
                return Err(format!(
                    "Detected {} coalesced GPIO5 recharge(s) during {journey}",
                    rig.optics.borrow().coalesced_recharges
                ).into());
            }
            if rig.machine.bus.cpu0_rtc_ops != 0 {
                return Err(format!(
                    "CPU0 performed {} RTC memory access(es) during active IR sampling",
                    rig.machine.bus.cpu0_rtc_ops
                ).into());
            }
            if rig.machine.bus.ir_sampling_cycles >= 24_000_000 {
                let writes_per_sec = rig.machine.bus.cpu0_shared_sram_writes
                    .saturating_mul(240_000_000)
                    / rig.machine.bus.ir_sampling_cycles;
                if writes_per_sec > 150_000 {
                    return Err(format!(
                        "CPU0 shared-SRAM write rate during IR sampling ({writes_per_sec}/s) exceeded 150000/s contention budget"
                    ).into());
                }
                let apb_per_sec = rig.machine.bus.cpu0_apb_ops
                    .saturating_mul(240_000_000)
                    / rig.machine.bus.ir_sampling_cycles;
                if apb_per_sec > 45_000 {
                    return Err(format!(
                        "CPU0 APB access rate during IR sampling ({apb_per_sec}/s) exceeded 45000/s bus-quietness budget"
                    ).into());
                }
                let iram_per_sec = rig.machine.bus.cpu0_iram_fetches
                    .saturating_mul(240_000_000)
                    / rig.machine.bus.ir_sampling_cycles;
                if iram_per_sec > 1_600_000 {
                    return Err(format!(
                        "CPU0 IRAM fetch rate during IR sampling ({iram_per_sec}/s) exceeded 1600000/s contention budget"
                    ).into());
                }
            }
            if journey == "retail-peer" {
                let us = rig
                    .optics
                    .borrow()
                    .min_turnaround_us
                    .ok_or("Retail peer never observed a packet turnaround gap")?;
                if us < 250 {
                    return Err(format!("Retail peer turnaround was only {us} us (< 250 us ROHM RPM841 guard)").into());
                }
                let eeprom_addr = *rig
                    .machine
                    .symbols
                    .iter()
                    .find(|(_, name)| name.as_str() == "eeprom")
                    .ok_or("Missing EEPROM")?
                    .0;
                let peer_eeprom = fs::read(stickwalker_e2e::knobs::var("STICK_PEER_EEPROM")?)?;
                let mut history = [0u8; 40];
                for (i, byte) in history.iter_mut().enumerate() {
                    *byte = rig
                        .machine
                        .bus
                        .read8(eeprom_addr + 0xde24 + 8 + i as u32)
                        .map_err(|e| format!("{e:?}"))?;
                }
                if history != peer_eeprom[0x83..0x83 + 40] {
                    return Err("StickWalker did not record retail Pokéwalker peer history".into());
                }
            }
            let optics = rig.optics.borrow();
            if story == "hot" && optics.sent.iter().filter(|wire| wire.as_slice() == [0xfc ^ 0xaa]).count() != 1 {
                return Err("Hot startup did not accept the first discovery reply".into());
            }
            if story == "hot" && optics.startup_light_samples == 0 {
                return Err(
                    "Hot-start traffic never reached the running sampler before its first probe"
                        .into(),
                );
            }
            if journey == "pair" && (optics.remaining() != 0 || optics.missed.is_some()) {
                return Err(format!(
                    "Only {} captured turns completed; {} remain. {:?}",
                    optics.exchanges,
                    optics.remaining(),
                    optics.missed
                )
                .into());
            }
            drop(optics);
            if !story.is_empty() {
                let ui = *rig
                    .machine
                    .symbols
                    .iter()
                    .find(|(_, n)| n.as_str() == "ui")
                    .ok_or("Missing host UI")?
                    .0;
                rig.open_settings()?;
                if rig.machine.bus.read32(ui).map_err(|e| format!("{e:?}"))? != 1 {
                    return Err("The completed connection left controls unresponsive".into());
                }
                for _ in 0..4 {
                    rig.press("side")?;
                }
                rig.center()?;
                if rig.machine.bus.read32(ui).map_err(|e| format!("{e:?}"))? != 0 {
                    return Err("Could not return to the game after the connection".into());
                }
            }
            return Ok(());
        }
        if args[4] != "controls-and-settings" {
            return Err("Unknown journey".into());
        }
        // Move through the native screens before opening the Stick overlay.
        let first = rig.frame();
        rig.press_fast("power")?;
        rig.press_fast("power")?;
        rig.run(160)?;
        let third = rig.frame();
        if first == third || rig.machine.reboots != 0 {
            return Err("Rapid Power presses did not page through the game".into());
        }
        if rig.pm.borrow().led_flashes != 0 {
            return Err("Power double-click triggered the PM1 status LED".into());
        }
        rig.open_settings()?;
        rig.snapshot(&output, "controls-and-settings")?;
        let settings = rig.frame();
        if settings.iter().all(|&pixel| pixel == 0) || settings == third {
            return Err("Power hold did not open Settings".into());
        }
        rig.walk(14)?;
        rig.center()?;
        rig.snapshot(&output, "controls")?;
        let controls = rig.frame();
        if controls == settings {
            return Err("Center did not open Controls".into());
        }
        rig.center()?; // Front + Side.
        for _ in 0..4 {
            rig.press("side")?;
        }
        rig.center()?; // Apply Front + Side using the old mapping.
        rig.open_settings()?;
        rig.press("front")?; // Center in Front + Side.
        rig.press("front")?; // Select Power + Side.
        for _ in 0..2 {
            rig.chord("front", "side")?; // Left in Front + Side.
        }
        rig.press("front")?; // Apply Power + Side.
        rig.open_settings()?;
        rig.chord("power", "side")?; // Center in Power + Side.
        rig.chord("power", "side")?; // Power + Front.
        rig.chord("power", "side")?; // All three.
        rig.press("side")?; // Remap the physical Power switch.
        rig.chord("power", "side")?;
        for _ in 0..3 {
            rig.press("side")?;
        }
        rig.chord("power", "side")?; // Apply and close.
        rig.open_settings()?;
        rig.press("power")?; // The remapped Center opens Controls.
        let remapped = rig.frame();
        if remapped == settings || remapped == controls {
            return Err("Controls did not show the new button assignments".into());
        }
        rig.press("front")?; // Left wraps from Buttons to Back.
        rig.press("power")?;
        rig.press("side")?; // Right in the new layout.
        rig.press("power")?; // Center toggles Orientation.
        rig.press("side")?;
        rig.press("power")?; // Palette.
        let game_shade = rig.machine.bus.pwm_output(38);
        rig.press("side")?; // Sound.
        rig.press("side")?; // Back to game.
        rig.press("power")?;
        rig.machine.reboot();
        rig.run(1200)?;
        if rig.machine.reboots == 0 {
            return Err("Simulated reset did not reboot".into());
        }
        let game_after_restart = rig.frame();
        rig.open_settings()?;
        if rig.frame() == settings {
            return Err("Settings did not survive Restart".into());
        }
        rig.snapshot(&output, "settings-after-restart")?;
        rig.usb_power(false, 3910);
        rig.run(91_000)?;
        let asleep = rig.frame().iter().all(|&pixel| pixel == 0);
        if !asleep || rig.machine.bus.sleep_cycles == 0 {
            return Err("Settings timeout did not enter screen-off light sleep".into());
        }
        rig.press("front")?;
        rig.run(350)?;
        rig.snapshot(&output, "wake")?;
        let awake = rig.frame();
        if awake == settings || awake.iter().all(|&pixel| pixel == 0) {
            return Err("Front did not wake into the game after Settings timed out".into());
        }
        if awake.iter().enumerate().any(|(i, pixel)| {
            let (x, y) = (i % 240, i / 240);
            let margin = !(24..216).contains(&x) || !(3..131).contains(&y);
            margin && *pixel != game_after_restart[i]
        }) {
            return Err("Settings pixels remained around the game after timeout and wake".into());
        }
        if rig.machine.bus.pwm_output(38) != game_shade {
            return Err("Settings changed game-controlled brightness".into());
        }
        speaker::observe(&mut rig);
        rig.open_settings()?;
        for _ in 0..4 { rig.press("side")?; } // Back to game.
        rig.press("power")?;
        rig.run(65000)?;
        rig.press("front")?;
        rig.run(400)?;
        if rig.frame().iter().all(|&pixel| pixel == 0) {
            return Err("Front did not wake from ordinary screen sleep".into());
        }
        if rig.machine.bus.pwm_output(38) != game_shade {
            return Err("Game-controlled Shade did not survive screen sleep".into());
        }
        Ok(())
    })();
    if result.is_ok()
        && matches!(
            journey,
            "first-boot" | "send" | "return" | "pair" | "gameplay" | "inventory"
        )
    {
        let address = *rig
            .machine
            .symbols
            .iter()
            .find(|(_, name)| name.as_str() == "eeprom")
            .ok_or("Missing firmware EEPROM symbol")?
            .0;
        let image: Vec<u8> = (0..65536)
            .map(|offset| rig.machine.bus.read8(address + offset))
            .collect::<Result<_, _>>()
            .map_err(|e| format!("{e:?}"))?;
        fs::write(output.join("live-eeprom.bin"), image)?;
    }
    let optics = rig.optics.borrow();
    if result.is_ok() && stickwalker_e2e::knobs::var_os("STICK_FAST_REPLY").is_some() {
        let probes = optics.sent.iter().take_while(|frame| frame.len() == 1).count();
        if probes != 1 { return Err(format!("Fast peer needed {probes} discovery probes").into()); }
    }
    fs::write(
        output.join("reply.txt"),
        optics
            .replies
            .iter()
            .map(|(at, bytes)| {
                format!(
                    "{at} {}\n",
                    bytes
                        .iter()
                        .map(|byte| format!("{byte:02x}"))
                        .collect::<String>()
                )
            })
            .collect::<String>(),
    )?;
    fs::write(
        output.join("walker.txt"),
        optics
            .sent
            .iter()
            .map(|frame| peer::hex(frame) + "\n")
            .collect::<String>(),
    )?;
    let cache_fills = rig
        .machine
        .bus
        .approximate_cache_stats()
        .map_or(0, |s| s.line_fills);
    fs::write(
        output.join("optical.txt"),
        format!(
            "turns={} remaining={} frames={} power_cut={} ir_ms={} sim_ms={} gpio_wait_cycles={} cpu0_apb_ops={} cpu0_iram_fetches={} cpu0_rtc_ops={} cpu0_sram_reads={} cpu0_sram_writes={} unfenced_recharges={} coalesced_recharges={} cache_fills={} min_turnaround_us={:?} failure={:?}\n",
            optics.exchanges,
            optics.remaining(),
            optics.sent.len(),
            optics.power_cut,
            rig.machine.bus.ir_sampling_cycles / CYCLES_PER_MS,
            rig.machine.bus.cycles() / CYCLES_PER_MS,
            rig.machine.gpio_wait_cycles,
            rig.machine.bus.cpu0_apb_ops,
            rig.machine.bus.cpu0_iram_fetches,
            rig.machine.bus.cpu0_rtc_ops,
            rig.machine.bus.cpu0_shared_sram_reads,
            rig.machine.bus.cpu0_shared_sram_writes,
            rig.machine.bus.unfenced_gpio5_recharges,
            optics.coalesced_recharges,
            cache_fills,
            optics.min_turnaround_us,
            optics.missed
        ),
    )?;
    fs::write(output.join("console.txt"), &rig.machine.console.all)?;
    if stickwalker_e2e::knobs::var_os("STICK_KEEP_FLASH").is_some() {
        fs::write(output.join("flash.bin"), &rig.machine.bus.flash)?;
    } else {
        fs::write(output.join("walker2.bin"), &rig.machine.bus.flash[SAVE..])?;
    }
    if result.is_ok() && rig.machine.bus.cache_disabled_faults != 0 {
        return Err(format!(
            "Detected {} flash access(es) while EXTMEM cache was disabled",
            rig.machine.bus.cache_disabled_faults
        )
        .into());
    }
    let expects_flash_write = matches!(
        journey,
        "pair" | "send" | "return" | "gift" | "reset-all" | "retail-peer" | "controls-and-settings"
    ) && !optics.power_cut
        && optics.diode_fault == DiodeFault::None
        && stickwalker_e2e::knobs::var_os("STICK_DROP_PULSE_IN_REPLY").is_none()
        && !optics.lost_reply;
    if result.is_ok() && expects_flash_write && rig.machine.bus.cache_suspends == 0 {
        return Err("Flash-writing journey never exercised EXTMEM cache-disable enforcement".into());
    }
    result
}
