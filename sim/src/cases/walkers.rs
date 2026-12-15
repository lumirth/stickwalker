//! Original walker optics and exchanges between two independent K150s.
use super::*;

pub(super) fn lead() {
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

pub(super) fn walk() {
    visitor("walk", Default::default());
}

// Replace one component at a time in the wider native studies. These two
// placements exercise the complete CPU, RMT and G5 circuit together.
pub(super) fn weak() {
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

pub(super) fn bright() {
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
pub(super) fn contrast() {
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
pub(super) fn shade() {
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

pub(super) fn twins() {
    two_players(30 * MS, false);
}

// Same issue rate, calibration, UI and button time. Both emit their first
// probe at once. Their random pauses can also coincide.
pub(super) fn simultaneous() {
    two_players(0, false);
}

pub(super) fn two_players(stagger: u64, moving: bool) {
    const TURN_START: u64 = 225 * MS;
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
                        start_us: (TURN_START / 240) as f64,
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
        // Halfway into the 300 ms swing the windows are still 31° apart.
        // Either player can hear an answer on their first listen.
        for (_, _, emissions, _) in &both {
            assert!(
                emissions[0].end < TURN_START + 150 * MS,
                "Start both searches while the windows still face away"
            );
        }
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
