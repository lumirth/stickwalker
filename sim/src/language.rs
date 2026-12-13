//! A tiny language pack for the synthetic cartridge. The game fetches
//! the same EEPROM slots it would in any language. Look for the supplied
//! words on the glass, independent of message boxes, animation and position.

pub const MENU: &str = "CONNECT";
pub const ALONE: &str = "NO TRAINER";
pub const ERROR: &str = "LINK ERROR";
pub const REFUSED: [&str; 2] = ["TRAINER", "REFUSED"];
pub const REMATCH: [&str; 2] = ["MET", "TODAY"];

fn columns(text: &str) -> Vec<u8> {
    text.bytes()
        .flat_map(|c| {
            let glyph = match c {
                b'A' => [0x7e, 0x11, 0x11, 0x11, 0x7e],
                b'C' => [0x3e, 0x41, 0x41, 0x41, 0x22],
                b'D' => [0x7f, 0x41, 0x41, 0x22, 0x1c],
                b'E' => [0x7f, 0x49, 0x49, 0x49, 0x41],
                b'F' => [0x7f, 0x09, 0x09, 0x09, 0x01],
                b'G' => [0x3e, 0x41, 0x49, 0x49, 0x7a],
                b'I' => [0, 0x41, 0x7f, 0x41, 0],
                b'K' => [0x7f, 0x08, 0x14, 0x22, 0x41],
                b'L' => [0x7f, 0x40, 0x40, 0x40, 0x40],
                b'M' => [0x7f, 0x02, 0x04, 0x02, 0x7f],
                b'N' => [0x7f, 0x04, 0x08, 0x10, 0x7f],
                b'O' => [0x3e, 0x41, 0x41, 0x41, 0x3e],
                b'R' => [0x7f, 0x09, 0x19, 0x29, 0x46],
                b'S' => [0x46, 0x49, 0x49, 0x49, 0x31],
                b'T' => [0x01, 0x01, 0x7f, 0x01, 0x01],
                b'U' => [0x3f, 0x40, 0x40, 0x40, 0x3f],
                b'Y' => [0x07, 0x08, 0x70, 0x08, 0x07],
                b' ' => [0; 5],
                _ => panic!("Add a glyph for {}", c as char),
            };
            glyph.into_iter().chain([0])
        })
        .collect()
}

// A continuation cursor in the last tile. Leave the border in the
// message raster intact when the game composes the two bitplanes.
const NEXT: [u8; 7] = [0, 0x0c, 0x1c, 0x3c, 0x1c, 0x0c, 0];

pub fn install(e: &mut [u8]) {
    let mut raster = |at: usize, width: usize, text: &str| {
        let words = columns(text);
        let start = at + width - words.len();
        for (x, v) in words.into_iter().enumerate() {
            for page in 0..2 {
                let dest = start + (page * width + x) * 2;
                let bits = (u16::from(v) << 4) >> (page * 8);
                e[dest..dest + 2].fill(bits as u8);
            }
        }
    };
    raster(0x910 + 2 * 320, 80, MENU);
    for (slot, label) in [
        (0, "CONNECTING"),
        (1, ALONE),
        (2, REFUSED[0]),
        (3, REFUSED[1]),
        (4, ERROR),
        (9, REMATCH[0]),
        (10, REMATCH[1]),
    ] {
        raster(0x2530 + slot * 384, 96, label);
    }
    let at = 0x638; // EEPROM_UI + offsetof(UiResources, next)
    for (x, bits) in NEXT.into_iter().enumerate() {
        e[at + 2 * x..at + 2 * x + 2].fill(bits);
    }
    e[at + 16..at + 24].fill(0xff);
}

pub fn prompt(panel: &[u16], colors: [u16; 2]) -> bool {
    find(panel, &NEXT, colors)
}

pub fn expect(panel: &[u16], colors: [u16; 2], text: &str) {
    let columns = columns(text);
    assert!(
        find(panel, &columns, colors),
        "Show the game's {text:?} raster from this save. Check the exported panel image."
    );
}

// A label can move anywhere on the 240 × 135 panel. Compare its
// own pixels in the selected palette. The frame can contain other text.
fn find(panel: &[u16], columns: &[u8], [ink, paper]: [u16; 2]) -> bool {
    let mut top = Vec::new();
    for &bits in columns {
        top.extend([if bits & 1 == 1 { ink } else { paper }; 2]);
    }
    panel.windows(top.len()).enumerate().any(|(start, row)| {
        start % 240 + top.len() <= 240
            && row == top
            && start + 13 * 240 + top.len() <= panel.len()
            && columns.iter().enumerate().all(|(x, col)| {
                (0..7).all(|y| {
                    let a = start + 2 * x + 480 * y;
                    let pair = [if col & (1 << y) != 0 { ink } else { paper }; 2];
                    panel[a..a + 2] == pair && panel[a + 240..a + 242] == pair
                })
            })
    })
}
