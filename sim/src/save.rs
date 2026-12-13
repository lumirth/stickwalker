// Byte offsets from pw's eeprom_map.h, records.h, save.h and resources.h.
// All test records are generated here, including the two-plane raster data.
use crate::wire::SAVE_SIZE;

const STATUS: usize = 0xed;
const PROGRESS: usize = 0x156;
pub const WALKER: usize = 0x610000;

fn checksum(bytes: &[u8]) -> u8 {
    bytes.iter().fold(1, |a, b| a.wrapping_add(*b))
}
fn mirror(e: &mut [u8], offset: usize, len: usize) {
    let end = offset + len;
    e[end] = checksum(&e[offset..end]);
    e.copy_within(offset..=end, offset + 256);
}
pub fn verify(e: &[u8]) {
    assert_eq!(e.len(), SAVE_SIZE);
    assert_eq!(&e[..8], b"nintendo");
    for (at, len) in [(0x83, 40), (STATUS, 104), (PROGRESS, 24), (0x16f, 1)] {
        // BootRestore preserves an unwritten pending-walk slot as two
        // erased bytes in both mirrors (EepromMirrorRead, MIRROR_NONE_VALID).
        if at == 0x16f && e[at..=at + 1] == [255, 255] {
            assert_eq!(e[at + 256..=at + 257], [255, 255]);
            continue;
        }
        assert_eq!(
            e[at + len],
            checksum(&e[at..at + len]),
            "bad checksum at {at:x}"
        );
        assert_eq!(
            e[at..=at + len],
            e[at + 256..=at + 256 + len],
            "mirrors at {at:x}"
        );
    }
}
pub fn paired(id: u32) -> Vec<u8> {
    let mut e = vec![0; SAVE_SIZE];
    e[..8].copy_from_slice(b"nintendo");
    e[STATUS + 12..STATUS + 16].copy_from_slice(&id.to_le_bytes());
    e[0x83..0x83 + 40].fill(0x8a);
    mirror(&mut e, 0x83, 40);
    e.copy_within(0x83..0x83 + 40, STATUS + 16);
    e[STATUS + 91] = 1;
    e[PROGRESS + 23] = 4 << 3;
    mirror(&mut e, STATUS, 104);
    mirror(&mut e, PROGRESS, 24);
    mirror(&mut e, 0x16f, 1);
    // A striped course marker on Home. Each menu label has a distinct bar.
    for x in 0..32 {
        for page in 0..3 {
            let at = 0x8fbe + page * 64 + x * 2;
            if x % 4 < 2 {
                e[at..at + 2].fill(255);
            }
        }
    }
    for i in 0..6 {
        let at = 0x910 + i * 320 + i * 24;
        e[at..at + 16].fill(255);
    }
    verify(&e);
    e
}
pub fn walking(id: u8) -> Vec<u8> {
    let mut e = paired(12345);
    e[0x83..0x83 + 40].fill(id);
    mirror(&mut e, 0x83, 40);
    e[STATUS + 16..STATUS + 56].fill(id);
    e[STATUS + 91] = 3;
    mirror(&mut e, STATUS, 104);
    e[0x8f00] = 25;
    for i in 0..10 {
        e[0x8f00 + 140 + 2 * i] = 100 + i as u8;
        e[0x8f00 + 180 + i] = 100;
    }
    e[0xcc00..0xce24].fill(id + 10);
    e[0xcc08..0xcc30].fill(id);
    e
}
pub fn with_progress() -> Vec<u8> {
    let mut e = walking(17);
    e[STATUS + 56] = 0x52;
    mirror(&mut e, STATUS, 104);
    e[PROGRESS..PROGRESS + 4].copy_from_slice(&123456u32.to_be_bytes());
    e[PROGRESS + 15] = 27;
    mirror(&mut e, PROGRESS, 24);
    e[0xb800 + 82] = 0x91;
    e[0xce80 + 96] = 21;
    e[0xde24 + 57] = 0x92;
    e
}

// pw_rtc.c increments pokemonMinutes even when the Pokémon slot is empty.
// These trials start at midnight and finish before the first hour.
pub fn after_minute(id: u32) -> Vec<u8> {
    let mut e = paired(id);
    e[PROGRESS + 16..PROGRESS + 18].copy_from_slice(&1u16.to_be_bytes());
    mirror(&mut e, PROGRESS, 24);
    e
}
pub fn trainer(e: &[u8]) -> u32 {
    u32::from_le_bytes(e[STATUS + 12..STATUS + 16].try_into().unwrap())
}
pub fn registered(e: &[u8]) -> bool {
    e[STATUS + 91] & 1 != 0
}
pub fn steps(e: &[u8]) -> u32 {
    u32::from_be_bytes(e[PROGRESS..PROGRESS + 4].try_into().unwrap())
}
pub fn seconds(e: &[u8]) -> u32 {
    u32::from_be_bytes(e[PROGRESS + 8..PROGRESS + 12].try_into().unwrap())
}
pub fn same_game(a: &[u8], b: &[u8]) {
    verify(a);
    verify(b);
    // RTC seconds and their checksums advance during the USB round trip.
    for i in 0..SAVE_SIZE {
        if !matches!(i,0x15e..=0x161|0x16e|0x25e..=0x261|0x26e) {
            assert_eq!(a[i], b[i], "EEPROM changed at {i:#06x}");
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn empty_slot_still_advances_both_minute_counters() {
        let expected = after_minute(12345);
        verify(&expected);
        for at in [0x166, 0x266] {
            assert_eq!(&expected[at..at + 2], &[0, 1]);
        }
    }

    #[test]
    #[should_panic(expected = "EEPROM changed at 0x0167")]
    fn a_missing_minute_must_not_pass_as_clock_rounding() {
        same_game(&after_minute(12345), &paired(12345));
    }
}
