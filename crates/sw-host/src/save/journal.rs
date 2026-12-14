//! Decode a partition image without running the firmware or prompting a new save.
//! Used by Desktop and by observers of a simulated power cut.

use anyhow::Result;
use anyhow::{bail, ensure};

pub const EEPROM: usize = 65536;
const BANK: usize = 0xe0000;
pub(super) fn u32le(p: &[u8], i: usize) -> u32 {
    u32::from_le_bytes(p[i..i + 4].try_into().unwrap())
}
fn crc(a: &[u8], b: &[u8]) -> u32 {
    let mut h = crc32fast::Hasher::new();
    h.update(a);
    h.update(b);
    h.finalize()
}

/// Offline diagnostics only; installs never decode current storage.
pub fn decode_current(data: &[u8]) -> Result<(Vec<u8>, Vec<u8>)> {
    let mut banks = Vec::new();
    for base in [0x10000, 0xf0000] {
        if data.len() < base + 0x11000 {
            continue;
        }
        let h = &data[base..base + 72];
        let image = &data[base + 4096..base + 0x11000];
        if &h[68..72] == b"SWK6" && crc(&h[..64], image) == u32le(h, 64) {
            banks.push((u32le(h, 0), base, image.to_vec(), h[8..64].to_vec()));
        }
    }
    let Some((_, base, mut image, mut runtime)) = banks.into_iter().max_by_key(|b| b.0) else {
        let header = [0x10000, 0xf0000, 0x11000, 0xf1000].iter().any(|&b| {
            data.get(b + 68..b + 72)
                .is_some_and(|m| &m[..3] == b"SWK" && (b'0'..=b'6').contains(&m[3]))
        });
        if !header && data.len() >= EEPROM && &data[..8] == b"nintendo" {
            return Ok((data[..EEPROM].to_vec(), vec![0; 56]));
        }
        bail!("No readable committed Stickwalker save.");
    };
    let mut at = 0x11000;
    while at + 72 <= BANK && base + at + 72 <= data.len() {
        let h = &data[base + at..base + at + 72];
        let size = u32le(h, 4) as usize;
        if &h[..4] != b"SWR6"
            || size > EEPROM + 12
            || at + 72 + size > BANK
            || base + at + 72 + size > data.len()
        {
            break;
        }
        let body = &data[base + at + 72..base + at + 72 + size];
        if crc(&h[..64], body) != u32le(h, 64) {
            break;
        }
        let mut next = image.clone();
        if apply_spans(&mut next, body, true).is_err() {
            break;
        }
        image = next;
        runtime = h[8..64].to_vec();
        at += 72 + size;
    }
    Ok((image, runtime))
}
pub(crate) fn apply_spans(image: &mut [u8], mut body: &[u8], zero_runs: bool) -> Result<()> {
    while !body.is_empty() {
        ensure!(body.len() >= 4, "Truncated save journal");
        let addr = u16::from_le_bytes([body[0], body[1]]) as usize;
        let encoded = u16::from_le_bytes([body[2], body[3]]);
        body = &body[4..];
        let zero = zero_runs && encoded & 0x8000 != 0;
        let count = if zero_runs { encoded & 0x7fff } else { encoded } as usize;
        ensure!(
            count > 0 && addr + count <= EEPROM,
            "Invalid save journal address"
        );
        if zero {
            image[addr..addr + count].fill(0);
        } else {
            ensure!(body.len() >= count, "Truncated save journal span");
            image[addr..addr + count].copy_from_slice(&body[..count]);
            body = &body[count..];
        }
    }
    Ok(())
}
