use super::*;
pub const ALL: &[(&str, fn())] = &[
    ("blank", blank),
    ("connect", connect),
    ("wiring", wiring),
    ("pair", pair),
    ("reset", reset),
    ("journey", journey),
    ("lead", lead),
    ("twins", twins),
    ("simultaneous", simultaneous),
    ("walk", walk),
    ("visitors", visitors),
    ("interrupted", interrupted),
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
    stick.infrared(0x32, 0);
    stick.report("cancelled", 0, false);
    save::same_game(&before, &stick.export());
    stick.status(0);
    let mut reboot = Device::boot(&stick.machine.bus.flash, true);
    save::same_game(&before, &reboot.export());
}

// The generated course alternates two black and two white game pixels.
// Check a run on the left edge, away from the animated character.
fn course(stick: &Device, name: &str) -> [u16; 2] {
    let frame = stick.screen(name);
    let row = &frame[51 * 240 + 24..][..16];
    let colors = [row[0], row[4]];
    assert_ne!(colors[0], colors[1], "{name}: missing course stripes");
    for (x, pixel) in row.iter().enumerate() {
        assert_eq!(*pixel, colors[(x / 4) % 2], "{name}: course stripe at {x}");
    }
    colors
}

fn connect_label(stick: &Device, name: &str, [ink, paper]: [u16; 2]) {
    let frame = stick.screen(name);
    // The synthetic Connect label starts at game x = 8 + 2*12.
    let row = &frame[3 * 240..];
    assert_eq!(row[87], paper, "{name}: background before Connect");
    assert_eq!(row[88..104], [ink; 16], "{name}: missing Connect label");
    assert_eq!(row[104], paper, "{name}: background after Connect");
}

// Assert the orientation on the actual LCD under either palette.
// Looking straight into the socket with the screen up, the marked
// holes should be at the emitter end, both above and below.
fn diode_guide(stick: &Device, name: &str) {
    let frame = stick.screen(name);
    let pixel = |x: usize, y: usize| frame[240 * y + x];
    let paper = pixel(0, 20);
    let ink = pixel(0, 0);
    assert_ne!(ink, paper);
    for y in [68, 79] {
        assert_eq!(pixel(120, y), ink, "Draw a lead to the socket");
        assert_ne!(pixel(137, y), paper, "Highlight the G5 and GND column");
        for column in 1..8 {
            assert_eq!(
                pixel(137 + column * 11, y),
                paper,
                "Leave the other columns open"
            );
        }
    }
    // A flat at the top and a lip on the lower edge.
    assert_eq!(pixel(58, 50), paper);
    assert_eq!(pixel(58, 74), ink);
}

fn wiring() {
    let mut stick = Device::paired();
    let before = stick.export();
    let home = course(&stick, "wired-home");
    stick.press(FRONT);
    let bus = &mut stick.machine.bus;
    bus.schedule_gpio(bus.cycles, 5, Some(false)).unwrap();
    stick.press(FRONT);
    let status = stick.status(0);
    let report = &status[267..];
    assert_eq!(&report[..5], b"SWIR\x01");
    assert_eq!(report[7], 9, "Check for a clamp during recharge");
    assert_eq!(
        &report[24..32],
        &[0; 8],
        "Leave the radio off while G5 is held low"
    );
    diode_guide(&stick, "clamped");
    stick.press(FRONT);
    assert_eq!(course(&stick, "dismiss"), home);
    save::same_game(&before, &stick.export());
    let bus = &mut stick.machine.bus;
    bus.schedule_gpio(bus.cycles, 5, None).unwrap();
    stick.press(FRONT);
    // Even intense steady daylight can overwhelm the pull-up. The
    // active drive should bring this correctly connected pad high.
    stick.exchange_light(
        SEND,
        4,
        optical::Scene {
            dc: 490.,
            sensitivity: 0.060,
            ripple: 0.6,
            ..Default::default()
        },
    );
    let frame = stick.screen("retry");
    assert_eq!(frame[67 * 240 + 24], home[0], "Draw the cartridge refusal");
    stick.report("retry", 3, false);
}

fn connect() {
    let mut stick = Device::paired();
    let home = course(&stick, "home");
    let before = stick.export();
    save::same_game(&save::paired(12345), &before);
    stick.press(FRONT);
    connect_label(&stick, "connect", home);
    stick.infrared(0x32, 4);
    let frame = stick.screen("refused");
    stick.report("refused", 3, false);
    // Two-line refusal frame. A timeout would draw the upper rule at y=48.
    assert_eq!(frame[67 * 240 + 24], home[0]);
    stick.press(FRONT);
    assert_eq!(course(&stick, "resumed"), home);
    stick.press(FRONT);
    connect_label(&stick, "reopened", home);
    save::same_game(&before, &stick.export());
}

const SEND: u32 = 0x32;
const MEET: u32 = 0;
const COLLECT: u32 = 0x60;
const RETURN: u32 = 0x40;
const UPDATE: u32 = 0x52;

// Inspect a USB export, then power cycle the K150, including its flash
// controller and boot ROM. Each new connection starts from that flash.
fn finish(stick: &mut Device, mode: u32, screen: &str, scene: optical::Scene) -> Vec<u8> {
    let before = stick.export();
    if save::registered(&before) {
        stick.press(FRONT);
    }
    let outcome = stick.exchange_light(mode, 15, scene);
    stick.screen(screen);
    stick.report(screen, 0, true);
    let after = stick.export();
    outcome.verify(&before, &after);
    *stick = stick.cold_start();
    save::same_game(&after, &stick.export());
    after
}

fn reset() {
    let mut image = empty_flash();
    image[WALKER..WALKER + wire::SAVE_SIZE].copy_from_slice(&save::with_progress());
    let mut stick = Device::boot(&image, true);
    let after = finish(&mut stick, 0x2a, "reset", Default::default());
    assert!(!save::registered(&after));
    assert_eq!(save::steps(&after), 0);
}

fn pair() {
    let mut stick = Device::boot(&empty_flash(), true);
    let after = finish(&mut stick, SEND, "paired", Default::default());
    assert_eq!(after[0x8f00], 25);
}

fn journey() {
    let mut stick = Device::boot(&empty_flash(), true);
    let mut step = |mode, name| finish(&mut stick, mode, name, Default::default());
    let paired = step(SEND, "paired");
    let met = step(MEET, "meeting");
    assert_eq!(met[0xce80 + 72], 109);
    assert_eq!(met[0xce80 + 0x8c + 136 + 132], 10);
    let collected = step(COLLECT, "collected");
    assert_eq!(collected[0xce80 + 72], 0);
    let home = step(RETURN, "returned");
    assert_eq!(home[0xed + 91] & 3, 1);
    let new = step(UPDATE, "next");
    assert_eq!(new[0x8f00], 133);
    assert_eq!(save::trainer(&paired), save::trainer(&new));
}

fn lead() {
    visitor(
        "lead",
        optical::Scene {
            stagger: 30_000.,
            cm: 10.,
            dc: 105.,
            ripple: 0.4,
            sensitivity: 0.035,
            ..Default::default()
        },
    );
}

fn walk() {
    visitor("walk", Default::default());
}

// Collecting gifts leaves the ten Trainer House records in place.
// A subsequent meeting has to move all of them on the same clock.
fn visitors() {
    let mut image = empty_flash();
    let e = &mut image[WALKER..WALKER + wire::SAVE_SIZE];
    e.copy_from_slice(&save::walking(19));
    for (i, record) in e[0xde24..0xde24 + 5480].chunks_mut(548).enumerate() {
        record.fill(81 + i as u8);
    }
    let mut stick = Device::boot(&image, true);
    finish(&mut stick, MEET, "visitors", Default::default());
}

// Block the second PEER_START. The follower has earned a gift and
// written our visit, the leader has heard no confirmation.
fn interrupted() {
    let mut image = empty_flash();
    image[WALKER..WALKER + wire::SAVE_SIZE].copy_from_slice(&save::walking(19));
    let mut stick = Device::boot(&image, true);
    let before = stick.export();
    stick.press(FRONT);
    let outcome = stick.exchange_light(
        MEET,
        15,
        optical::Scene {
            stagger: 30_000.,
            cover: 0x16,
            ..Default::default()
        },
    );
    outcome.verify_visitor(&before);
    let panel = stick.screen("interrupted");
    assert_ne!(
        panel[0],
        panel[30 * 240],
        "Draw the notice before rebuilding the log"
    );
    for y in [31, 53, 67] {
        assert!(
            panel[240 * y..240 * (y + 7)].contains(&panel[0]),
            "Print the warning at {y}"
        );
    }
    stick.report("interrupted", 2, false);
    assert_ne!(
        stick.status(0)[267 + 5] & 16,
        0,
        "Tell the player to check the other screen"
    );
    save::same_game(&before, &stick.export());
    stick = stick.cold_start();
    save::same_game(&before, &stick.export());
}

fn visitor(name: &str, scene: optical::Scene) {
    let mut image = empty_flash();
    image[WALKER..WALKER + wire::SAVE_SIZE].copy_from_slice(&save::walking(19));
    let mut stick = Device::boot(&image, true);
    finish(&mut stick, MEET, name, scene);
}

fn settings() {
    let mut stick = Device::paired();
    let original = course(&stick, "original");
    stick.board.borrow_mut().pm.power_key(true);
    stick.run(1750);
    stick.board.borrow_mut().pm.power_key(false);
    stick.run(170);
    stick.screen("settings");
    stick.press(SIDE);
    stick.press(SIDE);
    stick.press(FRONT);
    assert_eq!(stick.status(0)[74], 1);
    stick.press(SIDE);
    stick.press(SIDE);
    stick.press(FRONT);
    diode_guide(&stick, "diode-guide");
    stick.press(FRONT);
    stick.press(SIDE);
    stick.press(FRONT);
    let changed = course(&stick, "changed");
    assert_ne!(changed, original);
    let mut reboot = Device::boot(&stick.machine.bus.flash, true);
    assert_eq!(reboot.status(0)[74], 1);
    assert_eq!(course(&reboot, "restarted"), changed);
    save::same_game(&save::paired(12345), &reboot.export());
    let mut settings = reboot.status(0)[74..225].to_vec();
    let controls = settings[1..7].to_vec();
    settings[0] = 0x82; // Palette-only command must preserve the physical mappings.
    settings[1..7].fill(0xff);
    reboot.request(wire::SETTINGS, &settings);
    let after = reboot.status(0);
    assert_eq!(after[74], 2);
    assert_eq!(after[75..81], controls);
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
    assert!(error.iter().any(|p| *p != error[0]));
    let mut updated = save::paired(54321);
    updated[0x4000..0x4100].copy_from_slice(&[0xc0, 0xdb].repeat(128));
    stick.machine.bus.flash_log = Some(Vec::new());
    stick.import(&updated);
    let writes = stick.machine.bus.flash_log.take().unwrap();
    eprintln!("{} completed flash changes during recovery", writes.len());
    stick.run(500);
    stick.status(0);
    course(&stick, "imported");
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
    assert_eq!(save::trainer(&walk), 12345);
    eprintln!("{} steps, {} s", save::steps(&walk), save::seconds(&walk));
    let mut reboot = Device::boot(&stick.machine.bus.flash, true);
    save::same_game(&walk, &reboot.export());
}

fn power_cut() {
    let mut image = paired_flash();
    let bank = WALKER + 65536;
    // Force a real block erase of uncommitted media before first publication.
    image[bank..bank + 65536].fill(0);
    // The first bank is now published before the game accepts input.
    let mut stick = Device::boot_monitor(&image, true, true);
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
    save::same_game(&save::paired(12345), &saved);
    assert_eq!(&durable[WALKER..WALKER + 8], b"nintendo");
    assert_eq!(&image[WALKER..WALKER + 4], &[0; 4]);
}

fn sleep_wake() {
    let mut stick = Device::boot(&paired_flash(), false);
    let home = course(&stick, "awake");
    stick.run(58100);
    assert!(stick.lit(), "screen shut off before the idle countdown");
    stick.run(3000);
    assert!(
        !stick.machine.bus.periph.usb.connected,
        "USB host appeared on battery"
    );
    assert!(
        !stick.board.borrow().display_on(),
        "panel stayed on after timeout"
    );
    stick.run(2100);
    assert!(stick.time.timer > 0, "no timer wake during pocket sleep");
    let wakes = stick.time.gpio;
    stick.press(FRONT);
    assert!(stick.time.gpio > wakes, "Front did not wake the S3");
    assert!(
        stick.board.borrow().imu.drained > 0,
        "no motion FIFO data drained"
    );
    assert_eq!(course(&stick, "wake"), home);
    stick.press(FRONT);
    connect_label(&stick, "after-wake", home);
    stick.cable(true);
    stick.run(350);
    stick.status(0);
    let save = stick.export();
    save::same_game(&save::after_minute(12345), &save);
    let seconds = save::seconds(&save);
    eprintln!(
        "timer={} gpio={} elapsed={} ms saved={seconds} s",
        stick.time.timer,
        stick.time.gpio,
        stick.machine.bus.cycles / MS
    );
    assert!((64..=66).contains(&seconds), "wrong saved time {seconds}");
}

fn twins() {
    two_players(30 * MS);
}

// Same issue rate, calibration, UI and button time. Both emit their first
// probe at once. Only the identities break symmetry in the second round.
fn simultaneous() {
    two_players(0);
}

fn two_players(stagger: u64) {
    let simultaneous = stagger == 0;
    let scenes = [
        optical::Scene {
            sensitivity: 0.06,
            dc: 0.25,
            ..Default::default()
        },
        optical::Scene {
            sensitivity: 0.03,
            dc: 80.,
            ripple: 0.15,
            ..Default::default()
        },
    ];
    let scenes = if simultaneous { [scenes[0]; 2] } else { scenes };
    let [repeat1, repeat2] = optical::peers();
    // Each board lives entirely on its own host thread.
    let threads = optical::peers()
        .into_iter()
        .zip([repeat1, repeat2])
        .enumerate()
        .map(|(i, (target, rematch))| {
            std::thread::spawn(move || {
                let mut flash = empty_flash();
                let mut e = save::walking([19, 37][i]);
                for (j, b) in e[0x9100..0x9c00].iter_mut().enumerate() {
                    *b = (j * 71 + i * 23) as u8;
                }
                flash[WALKER..WALKER + e.len()].copy_from_slice(&e);
                let pin = if simultaneous || i == 0 {
                    k150::Unit::default()
                } else {
                    k150::Unit {
                        pull_ohm: 36_000,
                        pad_pf: 5.,
                        falling: 0.42,
                        rising: 0.61,
                        leakage_na: 21,
                        ..Default::default()
                    }
                };
                let mut d = Device::assembly(&flash, true, false, (1 + i) as u8, pin);
                let before = d.export();
                d.press(FRONT);
                d.cable(false);
                d.run(90);
                let sent = d.meet(scenes[i], target, stagger * i as u64, i == 1);
                d.cable(true);
                let after = d.export();
                d = d.cold_start();
                save::same_game(&after, &d.export());
                if !simultaneous {
                    // With the other player leading, encounter history
                    // must survive across the power loss on both devices.
                    d.press(FRONT);
                    let count = d.meet(scenes[i], rematch, stagger * (1 - i) as u64, i == 1);
                    assert_eq!(
                        count.trains, 3,
                        "Stop after the status and already-met messages"
                    );
                    save::same_game(&after, &d.export());
                    d.press(FRONT);
                    course(&d, &format!("after-rematch-{i}"));
                }
                (before, after, sent)
            })
        })
        .collect::<Vec<_>>();
    let both = threads
        .into_iter()
        .map(|h| h.join().unwrap())
        .collect::<Vec<_>>();
    let mut sends = [both[0].2.trains, both[1].2.trains];
    sends.sort();
    if simultaneous {
        assert!(
            both[0].2.first.abs_diff(both[1].2.first) < 240,
            "Overlap the first flashes"
        );
        assert_eq!(
            sends,
            [27, 28],
            "One repeat breaks the tie while the other Stick listens"
        );
    } else {
        assert_eq!(sends, [27, 27], "One probe per Stick");
    }
    for (i, (before, after, _)) in both.iter().enumerate() {
        optical::verify_guest(before, after, &both[1 - i].0);
        assert_eq!(
            &after[0xce80 + 72..0xce80 + 80],
            &[109, 0, 0, 0, 0, 0, 0, 0]
        );
        assert_eq!(after[0xce80 + 0x8c + 132], 10);
    }
}
