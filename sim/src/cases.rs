use super::*;
pub const ALL: &[(&str, fn())] = &[
    ("blank", blank),
    ("connect", connect),
    ("cancel", cancel),
    ("silent", silent),
    ("wiring", wiring),
    ("pair", pair),
    ("reset", reset),
    ("journey", journey),
    ("lead", lead),
    ("weak", weak),
    ("bright", bright),
    ("contrast", contrast),
    ("shade", shade),
    ("twins", twins),
    ("simultaneous", simultaneous),
    ("walk", walk),
    ("visitors", visitors),
    ("interrupted", interrupted),
    ("collection", collection),
    ("settings", settings),
    ("usb", usb),
    ("journal", journal),
    ("recovery", recovery),
    ("motion", motion),
    ("power-cut", power_cut),
    ("receipt", receipt),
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
    save::same_game(&before, &stick.retained());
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

fn cancel() {
    let mut stick = Device::paired();
    let home = course(&stick, "cancel-home");
    let before = stick.export();
    // Cancel with Side even while still holding Front. Then
    // release and re-press the very button that opened Connect.
    for (n, button, name) in [(1, SIDE, "tap-side"), (4, FRONT, "tap-front")] {
        stick.press(FRONT);
        stick.discover_alone(Some((n, button)));
        stick.report(name, 0, false).verify_silence(n);
        save::same_game(&before, &stick.retained());
        assert_eq!(course(&stick, name), home);
    }
    stick.press(FRONT);
    connect_label(&stick, "again", home);
    let outcome = stick.infrared(SEND, 4);
    outcome.verify_traffic(&before, stick.report("after-tap", 3, false));
    save::same_game(&before, &stick.export());
}

// Rows 32 and 48 in RenderIrResult become 67 and 99 on the panel.
// Check both the position of the rule and how many lines it encloses.
fn message_box(frame: &[u16], [ink, paper]: [u16; 2], lines: usize) {
    let first_row = 3 + 2 * (64 - lines * 16);
    // The blinking prompt replaces the bottom-right eight game pixels.
    for x in 24..200 {
        assert_eq!(
            frame[first_row * 240 + x],
            ink,
            "Draw the {lines}-line message"
        );
        assert_eq!(frame[129 * 240 + x], ink, "Close the message box");
    }
    assert_eq!(frame[(first_row - 1) * 240 + 24], paper);
}

fn silent() {
    let mut stick = Device::paired();
    let home = course(&stick, "silent-home");
    let before = stick.export();
    stick.press(FRONT);
    stick.discover_alone(None);
    stick.report("silent", 1, false).verify_silence(20);
    save::same_game(&before, &stick.retained());
    let frame = stick.screen("silent");
    message_box(&frame, home, 1);
    stick.press(FRONT);
    assert_eq!(course(&stick, "after-silence"), home);
}

fn connect() {
    let mut stick = Device::paired();
    let home = course(&stick, "home");
    let before = stick.export();
    save::same_game(&save::paired(12345), &before);
    stick.press(FRONT);
    connect_label(&stick, "connect", home);
    let outcome = stick.infrared(0x32, 4);
    let frame = stick.screen("refused");
    outcome.verify_traffic(&before, stick.report("refused", 3, false));
    message_box(&frame, home, 2);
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
    let durable = stick.retained();
    outcome.verify(&before, &durable);
    stick.screen(screen);
    outcome.verify_traffic(&before, stick.report(screen, 0, true));
    let after = stick.export();
    save::same_game(&durable, &after);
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
    // Cancel partway through the upload. Let the player try again
    // directly from the unpaired screen, without a power cycle.
    let initial = stick.retained();
    stick.infrared(SEND, 0);
    save::same_game(&initial, &stick.retained());
    let after = finish(&mut stick, SEND, "paired", Default::default());
    assert_eq!(after[0x8f00], 25);
}

// Recognize the background the cartridge actually supplied. The left
// eight columns of the top tile are clear of the moving sprite. Derive
// the shade mapping from the panel so this works with any palette.
fn draws_course(frame: &[u16], image: &[u8]) -> bool {
    let mut colors = [None; 4];
    for x in 0..8 {
        let address = 0x8fbe + 2 * x;
        for y in 0..8 {
            let index = ((image[address] >> y) & 1) * 2 + ((image[address + 1] >> y) & 1);
            let pixel = frame[(51 + y * 2) * 240 + 24 + x * 2];
            let color = &mut colors[usize::from(index)];
            if *color.get_or_insert(pixel) != pixel {
                return false;
            }
        }
    }
    colors.iter().all(Option::is_some) && (1..4).all(|i| !colors[..i].contains(&colors[i]))
}

fn play_on(stick: &mut Device, mode: u32, name: &str) -> (Vec<u8>, optical::Outcome) {
    let before = stick.retained();
    if save::registered(&before) {
        stick.press(FRONT);
    }
    let (after, outcome) = published(stick, mode, &before, false);
    let result = stick.screen(name);
    assert!(
        !draws_course(&result, &after),
        "Show the completion sequence"
    );
    let mut changes = 0;
    let mut last = result;
    for poll in 1..=100 {
        stick.run(200);
        let panel = stick.board.borrow().frame();
        changes += usize::from(last != panel);
        if draws_course(&panel, &after) {
            eprintln!(
                "{name} returned to the course in {} ms with {changes} visible changes",
                poll * 200
            );
            assert!(changes >= 1);
            stick.screen(&format!("{name}-home"));
            stick.run(450);
            return (after, outcome);
        }
        last = panel;
    }
    stick.screen("unfinished");
    panic!("Finish {name} and return to the course without another button or a reset");
}

fn journey() {
    // On battery for the whole walk. No export, restart or USB request
    // between games, even when checking the save at each boundary.
    let mut stick = Device::boot(&empty_flash(), false);
    let mut step = |mode, name| play_on(&mut stick, mode, name);
    let (paired, _) = step(SEND, "paired");
    let (met, _) = step(MEET, "meeting");
    assert_eq!(met[0xce80 + 72], 109);
    assert_eq!(met[0xce80 + 0x8c + 136 + 132], 10);
    let (collected, _) = step(COLLECT, "collected");
    assert_eq!(collected[0xce80 + 72], 0);
    let (home, _) = step(RETURN, "returned");
    assert_eq!(home[0xed + 91] & 3, 1);
    let (new, outcome) = step(UPDATE, "next");
    assert_eq!(new[0x8f00], 133);
    assert_eq!(save::trainer(&paired), save::trainer(&new));
    stick.cable(true);
    stick.run(350);
    outcome.verify_traffic(&home, stick.report("next", 0, true));
    assert_eq!(
        stick.status(0)[267 + 5] & 1,
        0,
        "The last trip ran on battery"
    );
    let last = stick.export();
    save::same_game(&new, &last);
    save::same_game(&last, &stick.cold_start().export());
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
    unconfirmed(
        "interrupted",
        save::walking(19),
        MEET,
        optical::Scene {
            stagger: 30_000.,
            cover: 0x16,
            ..Default::default()
        },
    );
}

// The console receives our Watts, gifts and history before it closes.
// Block that command after our pong, leaving both players with the data.
fn collection() {
    let mut game = save::with_progress();
    game[0xce80 + 72] = 109;
    unconfirmed(
        "collection",
        game,
        COLLECT,
        optical::Scene {
            cover: 0x66,
            ..Default::default()
        },
    );
}

fn unconfirmed(name: &str, game: Vec<u8>, mode: u32, scene: optical::Scene) {
    let mut image = empty_flash();
    image[WALKER..WALKER + wire::SAVE_SIZE].copy_from_slice(&game);
    let mut stick = Device::boot(&image, true);
    let before = stick.export();
    stick.press(FRONT);
    let outcome = stick.exchange_light(mode, 15, scene);
    outcome.verify_partner(&before);
    save::same_game(&before, &stick.retained());
    let panel = stick.screen(name);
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
    let traffic = stick.report(name, 2, false);
    if mode == COLLECT {
        traffic.verify_close();
    }
    assert_ne!(
        stick.status(0)[267 + 5] & 16,
        0,
        "Tell the player to check the other screen"
    );
    save::same_game(&before, &stick.export());
    stick = stick.cold_start();
    save::same_game(&before, &stick.export());
}

// Replace one component at a time in the wider native studies. These two
// placements exercise the complete CPU, RMT and G5 circuit together.
fn weak() {
    guest(
        "weak",
        k150::Unit {
            pull_ohm: 38_000,
            falling: 0.43,
            rising: 0.55,
            leakage_na: -15,
            ..Default::default()
        },
        optical::Scene {
            wiring_pf: 2.,
            drive: 0.25, // 0.9 mW/sr
            older: true,
            width: -1,
            stagger: 31_000.,
            yaw: 7.,
            dc: 60.,
            ripple: 0.09,
            filtered: true,
            drift: -0.0087,
            sensitivity: 0.032,
            ..Default::default()
        },
    );
}

fn bright() {
    guest(
        "bright",
        k150::Unit {
            pull_ohm: 55_000,
            falling: 0.57,
            rising: 0.63,
            ..Default::default()
        },
        optical::Scene {
            wiring_pf: 0.5,
            dc: 490.,
            sensitivity: 0.057,
            noise: 2.,
            width: 1,
            drift: 0.0087,
            ..Default::default()
        },
    );
}

// A long free discharge in a bright scene. Keep the weak partner
// while adding the upper indoor reference and a moving lamp.
fn contrast() {
    guest(
        "contrast",
        k150::Unit {
            pull_ohm: 35_000,
            falling: 1.26 / 3.3,
            rising: 1.46 / 3.3,
            ..Default::default()
        },
        optical::Scene {
            wiring_pf: 4.,
            drive: 0.25,
            yaw: 10.,
            stagger: 31_000.,
            dc: 490.,
            ripple: 0.784,
            sensitivity: 0.032,
            noise: 2.,
            width: -1,
            filtered: true,
            ..Default::default()
        },
    );
}

// Move a shadow across the 1,000 lux thermal cone in the illumination
// calculation. Only the background changes. The G5 current swings from
// 9.96 to 23.15 µA while the two players keep their lenses aligned.
fn shade() {
    visitor(
        "shade",
        optical::Scene {
            cm: 7.5,
            dc: (23.15 + 9.96) / (2. * 0.060),
            ripple: (23.15 - 9.96) / 2.,
            sensitivity: 0.060,
            hz: 2.,
            noise: 2.,
            filtered: true,
            stagger: 22_000.,
            ..Default::default()
        },
    );
}

fn visitor(name: &str, scene: optical::Scene) {
    guest(name, Default::default(), scene);
}

fn guest(name: &str, unit: k150::Unit, scene: optical::Scene) {
    let mut image = empty_flash();
    image[WALKER..WALKER + wire::SAVE_SIZE].copy_from_slice(&save::walking(19));
    let mut stick = Device::assembly(&image, true, false, 1, unit);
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

// The follower's last PEER_START is a receipt. Ask what survives power
// loss at every actual NOR operation and on the leading edge of that burst.
// No save driver state crosses a cut, only the contents of the flash chip.
fn receipt() {
    let mut image = empty_flash();
    image[WALKER..WALKER + wire::SAVE_SIZE].copy_from_slice(&save::walking(19));
    let mut stick = Device::boot(&image, false);
    stick.press(FRONT);
    let before = stick.retained();
    published(&mut stick, MEET, &before, true);
}

// During a visit as follower, or any of the four walk operations in
// journey, the last outgoing burst is a receipt. Find the first moment
// one distinguishing byte changes. Check the entire retained game on
// *every* side of that boundary, even during a 368-page upload.
fn published(
    stick: &mut Device,
    mode: u32,
    before: &[u8],
    reboot: bool,
) -> (Vec<u8>, optical::Outcome) {
    let mut image = stick.machine.bus.flash.clone();
    stick.machine.bus.flash_log = Some(Vec::new());
    let outcome = stick.infrared(mode, 15);
    let after = stick.retained();
    outcome.verify(before, &after);
    let ack = outcome.writes_before_last_tx.unwrap();
    let writes = stick.machine.bus.flash_log.take().unwrap();
    let mut publication = None;
    let marker = match mode {
        MEET | COLLECT => 0xce80 + 72,    // first visitor gift
        SEND | UPDATE | RETURN => 0x8f00, // companion
        _ => unreachable!(),
    };
    assert_ne!(before[marker], after[marker]);
    for (i, write) in writes.iter().enumerate() {
        let addr = write.offset..write.offset + write.bytes.len();
        let previous = image[addr.clone()].to_vec();
        image[addr.clone()].copy_from_slice(&write.bytes);
        let (saved, _) = journal::decode_current(&image[WALKER..]).unwrap();
        if publication.is_none() && saved[marker] == after[marker] {
            publication = Some(i + 1);
            if reboot {
                let mut cut = image.clone();
                cut[addr].copy_from_slice(&previous);
                save::same_game(before, &Device::boot(&cut, true).export());
                save::same_game(&after, &Device::boot(&image, true).export());
            }
        }
        let expected = if publication.is_some() {
            &after
        } else {
            before
        };
        save::same_game(expected, &saved);
    }
    assert!(image == stick.machine.bus.flash);
    let seal = publication.expect("Publish one complete game");
    eprintln!(
        "Mode {mode:02x} visible at write {seal} of {}, final TX after {ack}",
        writes.len()
    );
    assert!(seal <= ack, "Publish the game before confirming it on G46");
    (after, outcome)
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
                let durable = d.retained();
                d.cable(true);
                let after = d.export();
                let scene = if simultaneous {
                    "simultaneous"
                } else {
                    "friends"
                };
                let mut logs = vec![d.report(&format!("{scene}-{i}"), 0, true)];
                save::same_game(&durable, &after);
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
                    logs.push(d.report(&format!("rematch-{i}"), 5, false));
                    d.press(FRONT);
                    course(&d, &format!("after-rematch-{i}"));
                }
                (before, after, sent, logs)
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
    for (i, (before, after, _, logs)) in both.iter().enumerate() {
        let other = &both[1 - i].3;
        // With a simultaneous start both first probes are lost during TX.
        let probes = if simultaneous && both[i].2.trains == 28 {
            2
        } else {
            1
        };
        logs[0].verify_peer(&other[0], simultaneous || i == 0, probes);
        if !simultaneous {
            logs[1].verify_peer(&other[1], i == 1, 1);
        }
        optical::verify_guest(before, after, &both[1 - i].0);
        assert_eq!(
            &after[0xce80 + 72..0xce80 + 80],
            &[109, 0, 0, 0, 0, 0, 0, 0]
        );
        assert_eq!(after[0xce80 + 0x8c + 132], 10);
    }
}
