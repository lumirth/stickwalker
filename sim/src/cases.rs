//! The CLI lists these same functions. Each scenario boots a fresh flash image.
use super::*;

mod connection;
mod device;
mod transfers;
mod walkers;

pub const ALL: &[(&str, fn())] = &[
    ("blank", device::blank),
    ("connect", connection::connect),
    ("cancel", connection::cancel),
    ("silent", || connection::silent(false)),
    ("empty", || connection::silent(true)),
    ("wiring", connection::wiring),
    ("socket", connection::socket),
    ("pair", transfers::pair),
    ("reset", transfers::reset),
    ("journey", transfers::journey),
    ("lead", walkers::lead),
    ("weak", walkers::weak),
    ("bright", walkers::bright),
    ("contrast", walkers::contrast),
    ("shade", walkers::shade),
    ("twins", walkers::twins),
    ("simultaneous", walkers::simultaneous),
    ("approach", || walkers::two_players(175 * MS, true)),
    ("walk", walkers::walk),
    ("visitors", transfers::visitors),
    ("interrupted", transfers::interrupted),
    ("collection", transfers::collection),
    ("settings", device::settings),
    ("usb", device::usb),
    ("journal", device::journal),
    ("recovery", device::recovery),
    ("motion", device::motion),
    ("power-cut", device::power_cut),
    ("receipt", transfers::receipt),
    ("sleep", device::sleep_wake),
];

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
