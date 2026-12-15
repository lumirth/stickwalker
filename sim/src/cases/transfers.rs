//! Check both saves and the order of publication at every flash boundary.
use super::*;

pub(super) fn reset() {
    let mut image = empty_flash();
    image[WALKER..WALKER + wire::SAVE_SIZE].copy_from_slice(&save::with_progress());
    let mut stick = Device::boot(&image, true);
    let after = finish(&mut stick, 0x2a, "reset", Default::default());
    assert!(!save::registered(&after));
    assert_eq!(save::steps(&after), 0);
}

pub(super) fn pair() {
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

pub(super) fn journey() {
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

// Collecting gifts leaves the ten Trainer House records in place.
// A subsequent meeting has to move all of them on the same clock.
pub(super) fn visitors() {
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
pub(super) fn interrupted() {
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
pub(super) fn collection() {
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

// The follower's last PEER_START is a receipt. Ask what survives power
// loss at every actual NOR operation and on the leading edge of that burst.
// No save driver state crosses a cut, only the contents of the flash chip.
pub(super) fn receipt() {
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
