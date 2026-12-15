//! What the player sees before a connection, on cancellation and after a refusal.
use super::*;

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

pub(super) fn socket() {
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

pub(super) fn wiring() {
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

pub(super) fn cancel() {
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

pub(super) fn silent(empty: bool) {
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

pub(super) fn connect() {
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
