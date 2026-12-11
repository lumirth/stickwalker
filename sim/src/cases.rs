use super::*;
pub const ALL: &[(&str, fn())] = &[
    ("blank", blank),
    ("connect", connect),
    ("settings", settings),
    ("usb", usb),
    ("journal", journal),
    ("recovery", recovery),
    ("motion", motion),
    ("power-cut", power_cut),
    ("sleep", sleep_wake),
];

fn blank() {
    let mut stick = Device::boot(&empty_flash(), true);
    stick.status(0);
    let home = stick.screen("blank");
    assert!(home.iter().any(|p| *p != home[0]));
    let before = stick.export();
    assert!(!save::registered(&before));
    stick.press(FRONT);
    save::same_game(&before, &stick.export());
    stick.status(0);
    let mut reboot = Device::boot(&stick.machine.bus.flash, true);
    save::same_game(&before, &reboot.export());
}

fn connect() {
    let mut stick = Device::paired();
    let home = stick.screen("home");
    // The striped background starts at game pixel (0,24), doubled at (24,3).
    assert_ne!(home[51 * 240 + 24], home[51 * 240 + 28]);
    let before = stick.export();
    save::same_game(&save::paired(12345), &before);
    stick.press(FRONT);
    let menu = stick.screen("connect");
    // The Connect label (ordinal 2) has its bar at game x=8+2*12.
    assert_ne!(menu[3 * 240 + 88], menu[3 * 240 + 87]);
    assert_eq!(menu[3 * 240 + 88], home[51 * 240 + 24]);
    stick.press(FRONT);
    assert!(stick.screen("resumed") == home);
    stick.press(FRONT);
    assert!(stick.screen("reopened") == menu);
    save::same_game(&before, &stick.export());
}

fn settings() {
    let mut stick = Device::paired();
    let original = stick.screen("original");
    stick.board.borrow_mut().pm.power_key(true);
    stick.run(1750);
    stick.board.borrow_mut().pm.power_key(false);
    stick.run(170);
    let page = stick.screen("settings");
    assert!(page != original);
    stick.press(SIDE);
    stick.press(SIDE);
    stick.press(FRONT);
    assert_eq!(stick.status(0)[74], 1);
    stick.press(SIDE);
    stick.press(SIDE);
    stick.press(FRONT);
    let changed = stick.screen("changed");
    assert!(changed != page && changed != original);
    let mut reboot = Device::boot(&stick.machine.bus.flash, true);
    assert_eq!(reboot.status(0)[74], 1);
    assert!(reboot.screen("restarted") == changed);
    save::same_game(&save::paired(12345), &reboot.export());
    let mut settings = reboot.status(0)[74..225].to_vec();
    settings[0] = 0x82; // Palette-only command must preserve the physical mappings.
    settings[1..7].fill(0xff);
    reboot.request(wire::SETTINGS, &settings);
    assert_eq!(&reboot.status(0)[74..81], &[2, 0, 1, 1, 0, 4, 1]);
}

fn usb() {
    let mut stick = Device::paired();
    let previous = stick.export();
    let updated = save::paired(98765);
    stick.upload(0, &updated[..wire::CHUNK]);
    stick.status(0);
    stick.exchange(wire::PREPARE, &[], 1); // busy while a valid page is staged
    let partial = wire::frame(wire::WRITE, 0x1234, &[0x55; 512]);
    stick.machine.bus.periph.usb.host_input(&partial[..100]);
    stick.run(30);
    let mut reboot = Device::boot(&stick.machine.bus.flash, true);
    save::same_game(&previous, &reboot.export());
    stick.cable(false);
    stick.run(2200);
    stick.cable(true);
    stick.run(200);
    stick.request(wire::IDENTIFY, &[]);
    save::same_game(&previous, &stick.export());
}

// In a journal the last payload program makes the record pass its CRC.
// Reboot from the flash contents on either side of that actual SPI operation.
fn journal() {
    let mut stick = Device::paired();
    let previous = stick.export();
    let mut image = stick.machine.bus.flash.clone();
    let updated = save::paired(98765);
    stick.machine.bus.flash_log = Some(Vec::new());
    stick.import(&updated);
    let writes = stick.machine.bus.flash_log.take().unwrap();
    let (last, prefix) = writes.split_last().expect("import did not program flash");
    assert!(
        last.offset >= WALKER + 0x21000 && last.bytes.len() <= 256,
        "expected a journal program"
    );
    for write in prefix {
        image[write.offset..write.offset + write.bytes.len()].copy_from_slice(&write.bytes);
    }
    let mut reboot = Device::boot(&image, true);
    save::same_game(&previous, &reboot.export());
    image[last.offset..last.offset + last.bytes.len()].copy_from_slice(&last.bytes);
    assert!(image == stick.machine.bus.flash, "unobserved SPI writes");
    let mut reboot = Device::boot(&image, true);
    save::same_game(&updated, &reboot.export());
}

fn recovery() {
    let mut bad = empty_flash();
    bad[WALKER] = 0;
    let mut stick = Device::boot(&bad, true);
    stick.status(2);
    let error = stick.screen("recovery");
    let mut updated = save::paired(54321);
    updated[0x4000..0x4100].copy_from_slice(&[0xc0, 0xdb].repeat(128));
    stick.import(&updated);
    stick.run(500);
    stick.status(0);
    assert!(error != stick.screen("restored"));
    save::same_game(&updated, &stick.export());
    let mut reboot = Device::boot(&stick.machine.bus.flash, true);
    save::same_game(&updated, &reboot.export());
}

fn motion() {
    let mut stick = Device::paired();
    stick.run(8100);
    let still = stick.export();
    assert_eq!(save::steps(&still), 0);
    stick.start_walking();
    stick.run(16100);
    let walk = stick.export();
    assert!(save::steps(&walk) > 0);
    assert!((15..=17).contains(&(save::seconds(&walk) - save::seconds(&still))));
    assert!(stick.board.borrow().imu.reads > 300);
    eprintln!("{} steps, {} s", save::steps(&walk), save::seconds(&walk));
    let mut reboot = Device::boot(&stick.machine.bus.flash, true);
    save::same_game(&walk, &reboot.export());
}

fn power_cut() {
    let mut image = paired_flash();
    let bank = WALKER + 65536;
    // Force a real block erase of uncommitted media before first publication.
    image[bank..bank + 65536].fill(0);
    let mut stick = Device::boot(&image, true);
    image.clone_from(&stick.machine.bus.flash);
    stick.machine.bus.flash_log = Some(Vec::new());
    stick.start_walking();
    stick.run(12100);
    stick.request(wire::PREPARE, &[]);
    // Reconstruct the persistent image after each command. No game state,
    // flash driver functions or transaction flags cross the power cut.
    let mut pre = None;
    let mut post = None;
    let mut erased = None;
    for write in stick.machine.bus.flash_log.take().unwrap() {
        let at = write.offset;
        let data = &write.bytes;
        if at == bank + 68 {
            pre = Some(image.clone());
        }
        image[at..at + data.len()].copy_from_slice(data);
        if at == bank + 68 {
            assert_eq!(data, b"SWK6");
            post = Some(image.clone());
        }
        if at == bank && data.len() >= 4096 {
            erased = Some(image.clone());
        }
    }
    assert!(image == stick.machine.bus.flash);
    for cut in [
        erased.expect("no bank erase"),
        pre.expect("no publication marker"),
    ] {
        let mut restart = Device::boot(&cut, true);
        save::same_game(&save::paired(12345), &restart.export());
    }
    let durable = post.expect("no completed bank");
    let mut restart = Device::boot(&durable, true);
    let saved = restart.export();
    save::same_game(&durable[bank + 4096..bank + 4096 + wire::SAVE_SIZE], &saved);
    assert_eq!(save::trainer(&saved), 12345);
    assert!(save::steps(&saved) > 0);
}

fn sleep_wake() {
    struct Outcome {
        cycles: u64,
        rtc: u64,
        menu: Vec<u16>,
        status: Vec<u8>,
        save: Vec<u8>,
        flash: Vec<u8>,
        advances: u64,
    }
    let trial = |single_tick| {
        let mut stick = Device::boot(&paired_flash(), false);
        stick.sleep.single_tick = single_tick;
        let home = stick.screen("awake");
        stick.run(58100);
        assert!(stick.board.borrow().display_on());
        stick.run(3000);
        assert!(
            !stick.machine.bus.periph.usb.connected,
            "USB host appeared while running on battery"
        );
        assert!(
            !stick.board.borrow().display_on(),
            "panel stayed on after timeout"
        );
        assert!(
            stick.machine.bus.periph.rtc.light_sleep_requested(),
            "RTC never entered light sleep"
        );
        stick.run(2100);
        assert!(stick.sleep.timer > 0 && stick.machine.bus.periph.rtc.light_sleep_requested());
        stick.press(FRONT);
        assert_eq!(stick.sleep.gpio, 1);
        assert!(stick.board.borrow().imu.drained > 0);
        assert!(home == stick.screen("wake"));
        stick.press(FRONT);
        let menu = stick.screen("after-wake");
        assert!(home != menu);
        stick.cable(true);
        stick.run(350);
        let status = stick.status(0);
        let save = stick.export();
        assert!(
            (64..=66).contains(&save::seconds(&save)),
            "wrong saved time {}",
            save::seconds(&save)
        );
        let bus = &stick.machine.bus;
        assert_eq!(
            bus.periph.rtc.ram.read(0x74) >> 30,
            2,
            "check RTC_CLK_SRC_INT_8MD256 selection"
        );
        let [low, _, high, ..] = bus.periph.residency().expect("use the K150 clock model");
        assert!(
            low > 0 && high > 0,
            "check esp_pm_configure and locks, no 10 or 80 MHz residency"
        );
        let cycles = stick.machine.bus.cycles;
        stick.machine.bus.flush_ticks();
        let rtc = stick.machine.bus.periph.rtc.slow_ticks;
        Outcome {
            cycles,
            rtc,
            menu,
            status,
            save,
            flash: stick.machine.bus.flash,
            advances: stick.sleep.advances,
        }
    };
    let reference = trial(true);
    let batched = trial(false);
    assert!(reference.advances > batched.advances && batched.advances > 0);
    assert_eq!(reference.cycles, batched.cycles);
    assert_eq!(reference.rtc, batched.rtc);
    assert!(reference.menu == batched.menu, "different menu pixels");
    assert!(reference.status == batched.status, "different USB status");
    assert!(reference.save == batched.save, "different USB export");
    assert!(reference.flash == batched.flash, "different flash contents");
    eprintln!(
        "RTC advances {} vs {}, {} elapsed cycles",
        reference.advances, batched.advances, batched.cycles
    );
}
