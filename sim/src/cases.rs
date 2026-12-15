use super::*;
pub const ALL: &[(&str, fn())] = &[
    ("blank", blank),
    ("connect", connect),
    ("cancel", cancel),
    ("silent", || silent(false)),
    ("empty", || silent(true)),
    ("wiring", wiring),
    ("socket", socket),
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
    ("approach", || two_players(175 * MS, true)),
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
    stick.cancel_upload(0x32);
    save::same_game(&before, &stick.retained());
    stick.report("cancelled", 0, false);
    save::same_game(&before, &stick.export());
    stick.status(0);
    let mut reboot = Device::boot(&stick.machine.bus.flash, true);
    save::same_game(&before, &reboot.export());
}

// Identify the supplied course by its repeated stripe, wherever
// the game drew it. The two shades also tell us the current palette.
fn course(stick: &Device, name: &str) -> [u16; 2] {
    let frame = stick.screen(name);
    let paper = frame[0];
    for run in frame
        .as_chunks::<240>()
        .0
        .iter()
        .flat_map(|line| line.windows(32))
    {
        let ink = run[0];
        if ink != paper
            && run
                .as_chunks::<4>()
                .0
                .iter()
                .enumerate()
                .all(|(i, g)| *g == [[ink, paper][i % 2]; 4])
        {
            return [ink, paper];
        }
    }
    panic!("{name}: return to the player's course");
}

// The LCD is photographed in fixed glass coordinates. Compare silhouettes
// after rotating back into the player's view. The 192-pixel game area must
// keep its menu label. Nothing should appear beside the wrong connector.
fn alert(stick: &Device, name: &str, palette: [u16; 2], flipped: bool) -> Vec<(usize, usize)> {
    let mut frame = stick.screen(name);
    let [ink, paper] = palette;
    let mut points = Vec::new();
    for (i, &shade) in frame.iter().enumerate() {
        let (x, y) = (i % 240, i / 240);
        if (24..216).contains(&x) || shade == paper {
            continue;
        }
        assert!(
            x < 24 && y < 68,
            "{name}: keep the alert beside G5 on the glass"
        );
        assert_eq!(shade, ink, "{name}: use the selected palette");
        points.push(if flipped { (239 - x, 134 - y) } else { (x, y) });
    }
    if flipped {
        frame.reverse();
    }
    language::expect(&frame, palette, language::MENU);
    if let Some(left) = points.iter().map(|p| p.0).min() {
        let top = points.iter().map(|p| p.1).min().unwrap();
        for (x, y) in &mut points {
            *x -= left;
            *y -= top;
        }
        points.sort_unstable();
    }
    points
}

fn socket() {
    use optical::Contact::*;
    let mut stick = Device::paired();
    let colors = course(&stick, "home");
    stick.press(FRONT);
    assert!(alert(&stick, "ready", colors, false).is_empty());
    stick.socket.set(Empty);
    stick.run(350);
    let missing = alert(&stick, "missing", colors, false);
    assert!(
        !missing.is_empty(),
        "Show an empty socket without having to start Connect"
    );
    stick.socket.set(Reversed);
    stick.run(350);
    let reversed = alert(&stick, "reversed", colors, false);
    assert!(
        !reversed.is_empty() && reversed != missing,
        "Distinguish a clamp from an empty socket"
    );

    let mut settings = stick.status(0)[74..225].to_vec();
    settings[1] = 1;
    let [ink, paper] = [0x40acu16, 0xff99u16];
    settings[7..9].copy_from_slice(&paper.to_le_bytes());
    settings[13..15].copy_from_slice(&ink.to_le_bytes());
    stick.request(wire::SETTINGS, &settings);
    stick.run(400);
    assert_eq!(alert(&stick, "flipped", [ink, paper], true), reversed);
    stick.socket.set(Empty);
    stick.run(350);
    assert_eq!(alert(&stick, "unplugged", [ink, paper], true), missing);
    stick.socket.set(Fitted(optical::Scene {
        dc: 0.,
        ..Default::default()
    }));
    stick.run(350);
    assert!(alert(&stick, "dark", [ink, paper], true).is_empty());
    // 48 µA puts the weak equilibrium at 1.14 V, below the input
    // threshold. A short stays low under active drive too.
    stick.socket.set(Fitted(optical::Scene {
        dc: 800.,
        sensitivity: 0.060,
        ..Default::default()
    }));
    stick.run(350);
    assert!(alert(&stick, "active", [ink, paper], true).is_empty());
}

fn wiring() {
    let mut stick = Device::paired();
    let brightness = stick.brightness();
    let before = stick.export();
    let home = course(&stick, "wired-home");
    stick.socket.set(optical::Contact::Reversed);
    stick.press(FRONT);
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
    language::expect(&stick.screen("clamped"), home, language::ERROR);
    assert_eq!(
        stick.brightness(),
        brightness,
        "Release the backlight on a wiring error"
    );
    stick.socket.set(optical::Contact::Empty);
    stick.run(350);
    let bytes = stick.fetch_report("clamped");
    let snapshot = swir::parse(&bytes)
        .unwrap()
        .socket
        .expect("Inspect G5 before Connect");
    assert_eq!(
        &snapshot[12..14],
        &[2, 3],
        "Keep the pre-link clamp after unplugging"
    );
    stick.press(FRONT);
    assert_eq!(course(&stick, "dismiss"), home);
    save::same_game(&before, &stick.export());
    stick.socket.set(optical::Contact::Fitted(optical::Scene {
        dc: 490.,
        sensitivity: 0.060,
        ..Default::default()
    }));
    stick.press(FRONT);
    assert!(
        alert(&stick, "bright", home, false).is_empty(),
        "Distinguish daylight from a short"
    );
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
    for line in language::REFUSED {
        language::expect(&frame, home, line);
    }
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
    language::expect(&stick.screen("again"), home, language::MENU);
    let outcome = stick.infrared(SEND, 4);
    outcome.verify_traffic(&before, stick.report("after-tap", 3, false));
    save::same_game(&before, &stick.export());
}

fn silent(empty: bool) {
    let mut stick = Device::paired();
    if empty {
        stick.socket.set(optical::Contact::Empty);
    } else {
        stick.socket.set(optical::Contact::Fitted(optical::Scene {
            dc: 100.,
            noise: 2.,
            coupling: optical::Coupling {
                first_us: 37.,
                period_us: 1000.,
                // A short load hits the center of a valley and leaves
                // the reference banks on either side undisturbed.
                width_us: 2.,
                edge_fc: -100.,
                level_mv: 10.,
            },
            ..Default::default()
        }));
    }
    let home = course(&stick, "silent-home");
    let before = stick.export();
    stick.press(FRONT);
    stick.discover_alone(None);
    let name = if empty { "empty" } else { "silent" };
    stick.report(name, 1, false).verify_silence(20);
    save::same_game(&before, &stick.retained());
    let frame = stick.screen(name);
    language::expect(&frame, home, language::ALONE);
    stick.press(FRONT);
    assert_eq!(course(&stick, "after-silence"), home);
    if !empty {
        // Reopen from the same game, with the room now bright and the
        // cartridge present. It should get our status on the first probe.
        stick.press(FRONT);
        let outcome = stick.exchange_light(
            SEND,
            4,
            optical::Scene {
                dc: 490.,
                noise: 2.,
                ..Default::default()
            },
        );
        outcome.verify_traffic(&before, stick.report("after-silence", 3, false));
        save::same_game(&before, &stick.export());
    }
}

fn connect() {
    let mut stick = Device::paired();
    let home = course(&stick, "home");
    let before = stick.export();
    save::same_game(&save::paired(12345), &before);
    stick.press(FRONT);
    language::expect(&stick.screen("connect"), home, language::MENU);
    let outcome = stick.infrared(0x32, 4);
    let frame = stick.screen("refused");
    outcome.verify_traffic(&before, stick.report("refused", 3, false));
    for line in language::REFUSED {
        language::expect(&frame, home, line);
    }
    let initial = language::prompt(&frame, home);
    for _ in 0..6 {
        stick.run(150);
        if language::prompt(&stick.board.borrow().frame(), home) != initial {
            break;
        }
    }
    let next = stick.screen("prompt");
    assert_ne!(
        language::prompt(&next, home),
        initial,
        "Let the game blink the continue cursor while awaiting dismissal"
    );
    for line in language::REFUSED {
        language::expect(&next, home, line);
    }
    stick.press(FRONT);
    assert_eq!(course(&stick, "resumed"), home);
    stick.press(FRONT);
    language::expect(&stick.screen("reopened"), home, language::MENU);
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
    stick.cancel_upload(SEND);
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
    let home = course(&stick, "before");
    let before = stick.export();
    stick.press(FRONT);
    let outcome = stick.exchange_light(mode, 15, scene);
    outcome.verify_partner(&before);
    save::same_game(&before, &stick.retained());
    language::expect(&stick.screen(name), home, language::ERROR);
    let traffic = stick.report(name, 2, false);
    if mode == COLLECT {
        traffic.verify_close();
    }
    assert_ne!(
        stick.status(0)[267 + 5] & 16,
        0,
        "Retain the uncertain remote outcome in the Desktop report"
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
    let ready = stick.screen("diode-guide");
    let mut check = |contact, name| {
        stick.socket.set(contact);
        stick.run(350);
        stick.screen(name)
    };
    let missing = check(optical::Contact::Empty, "guide-empty");
    let reversed = check(optical::Contact::Reversed, "guide-reversed");
    assert!(
        missing != ready && reversed != ready && missing != reversed,
        "Update the guide as the player removes or reverses the diode"
    );
    let fitted = optical::Contact::Fitted(Default::default());
    assert!(
        check(fitted, "guide-refitted") == ready,
        "Show Ready again after the player fixes the connection"
    );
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
    language::expect(&stick.screen("after-wake"), home, language::MENU);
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
    two_players(30 * MS, false);
}

// Same issue rate, calibration, UI and button time. Both emit their first
// probe at once. Their random pauses can also coincide.
fn simultaneous() {
    two_players(0, false);
}

fn two_players(stagger: u64, moving: bool) {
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
                let mut setup = scenes[i];
                if moving {
                    setup.turn = optical::Turn {
                        start_us: 225_000.,
                        degrees: 65.,
                    };
                }
                let sent = d.meet(setup, target, stagger * i as u64, i == 1);
                let durable = d.retained();
                d.cable(true);
                let after = d.export();
                let scene = if moving {
                    "approach"
                } else if simultaneous {
                    "simultaneous"
                } else {
                    "friends"
                };
                let mut logs = vec![d.report(&format!("{scene}-{i}"), 0, true)];
                save::same_game(&durable, &after);
                d = d.cold_start();
                save::same_game(&after, &d.export());
                if !simultaneous && !moving {
                    // With the other player leading, encounter history
                    // must survive across the power loss on both devices.
                    let home = course(&d, &format!("reboot-{i}"));
                    d.press(FRONT);
                    let replies = d.meet(scenes[i], rematch, stagger * (1 - i) as u64, i == 1);
                    assert_eq!(
                        replies.len(),
                        3,
                        "Stop after the status and already-met messages"
                    );
                    save::same_game(&after, &d.export());
                    let failed = d.screen(&format!("rematch-{i}"));
                    for line in language::REMATCH {
                        language::expect(&failed, home, line);
                    }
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
    let mut sends = [both[0].2.len(), both[1].2.len()];
    sends.sort();
    let ties = optical::opening_collisions(&both[0].2, &both[1].2);
    if simultaneous {
        assert!(
            ties > 0 && both[0].2[0].start.abs_diff(both[1].2[0].start) < 240,
            "Overlap the first flashes"
        );
        assert_eq!(
            sends,
            [26 + ties, 27 + ties],
            "After the collisions, answer the first clear probe and finish the visit"
        );
    } else if moving {
        assert!(
            sends[0] > 27,
            "Both people must be searching before they come into view"
        );
    } else {
        assert_eq!(sends, [27, 27], "One probe per Stick");
    }
    for (i, (before, after, _, logs)) in both.iter().enumerate() {
        let other = &both[1 - i].3;
        if moving {
            logs[0].verify_approach(&other[0]);
        } else if simultaneous {
            let probes = both[i].2.len() - 26;
            logs[0].verify_peer(&other[0], ties, probes);
        } else {
            logs[0].verify_peer(&other[0], usize::from(i == 0), 1);
            logs[1].verify_peer(&other[1], usize::from(i == 1), 1);
        }
        optical::verify_guest(before, after, &both[1 - i].0);
        assert_eq!(
            &after[0xce80 + 72..0xce80 + 80],
            &[109, 0, 0, 0, 0, 0, 0, 0]
        );
        assert_eq!(after[0xce80 + 0x8c + 132], 10);
    }
}
