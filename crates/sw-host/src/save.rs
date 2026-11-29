use anyhow::{Context, Result, bail, ensure};
use std::{
    fs,
    io::{Read, Write},
    path::Path,
};

pub const EEPROM: usize = 65536;
pub const WALKER: usize = 0x610000;
pub const FLASH: usize = 8 << 20;
const BANK: usize = 0xe0000;
fn u32le(p: &[u8], i: usize) -> u32 {
    u32::from_le_bytes(p[i..i + 4].try_into().unwrap())
}
fn crc(a: &[u8], b: &[u8]) -> u32 {
    let mut h = crc32fast::Hasher::new();
    h.update(a);
    h.update(b);
    h.finalize()
}

/// Bound both allocation and the actual read if the file grows after opening.
pub fn read_limited(path: &Path, limit: usize) -> Result<Vec<u8>> {
    ensure!(fs::metadata(path)?.is_file(), "Choose a file.");
    let file = fs::File::open(path)?;
    let meta = file.metadata()?;
    ensure!(
        meta.is_file() && meta.len() <= limit as u64,
        "The selected file is too large."
    );
    let mut bytes = Vec::with_capacity(meta.len() as usize);
    file.take(limit as u64 + 1).read_to_end(&mut bytes)?;
    ensure!(bytes.len() <= limit, "The selected file is too large.");
    Ok(bytes)
}

#[derive(Debug)]
pub struct EepromImage(Box<[u8; EEPROM]>);

impl EepromImage {
    pub fn load(path: &Path) -> Result<Self> {
        Self::parse(read_limited(path, EEPROM)?)
    }

    pub fn parse(bytes: Vec<u8>) -> Result<Self> {
        validate_eeprom(&bytes)?;
        Ok(Self(
            bytes
                .into_boxed_slice()
                .try_into()
                .expect("validated EEPROM size"),
        ))
    }

    pub fn bytes(&self) -> &[u8] {
        self.0.as_slice()
    }

    pub fn device_id(&self) -> &[u8] {
        &self.0[0x0083..0x0083 + 40]
    }

    /// Re-key the 40-byte walker identity mirrors (0x0083/0x0183), DeviceStatus
    /// mirrors (0x00ED/0x01ED + checksums), and outgoing OwnRecords.deviceId
    /// (0xCC08 when a Pokemon is strolling) to this Stick's deterministic MAC ID.
    pub fn rekey_device_id(&mut self, mac: [u8; 6]) {
        let id = device_id_from_mac(mac);
        let mirror_sum = |slice: &[u8]| -> u8 {
            slice
                .iter()
                .fold(1u8, |acc, &byte| acc.wrapping_add(byte))
        };
        for base in [0x0083usize, 0x0183usize] {
            self.0[base..base + 40].copy_from_slice(&id);
            self.0[base + 40] = mirror_sum(&self.0[base..base + 40]);
        }
        for base in [0x00EDusize, 0x01EDusize] {
            self.0[base + 16..base + 56].copy_from_slice(&id);
            self.0[base + 104] = mirror_sum(&self.0[base..base + 104]);
        }
        if (self.0[0x00ED + 91] & 0x02) != 0 {
            self.0[0xCC08..0xCC08 + 40].copy_from_slice(&id);
        }
    }
}

/// Deterministic 40-byte binary factory-style ID matching firmware `pw_host_device_id`.
pub fn device_id_from_mac(mac: [u8; 6]) -> [u8; 40] {
    let mut id = [0u8; 40];
    let mut state = 0x5354_4943_4b57_4b52u64;
    for byte in mac {
        state = (state ^ u64::from(byte)).wrapping_mul(0x0100_0000_01b3);
    }
    for slot in &mut id[..28] {
        state ^= state >> 30;
        state = state.wrapping_mul(0xbf58_476d_1ce4_e5b9);
        state ^= state >> 27;
        state = state.wrapping_mul(0x94d0_49bb_1331_11eb);
        state ^= state >> 31;
        *slot = (state >> 56) as u8;
    }
    id[34..40].copy_from_slice(&mac);
    id
}

/// Legacy 0.1.x 40-byte text-prefixed walker ID ("StickS3 native Pokewalker port" + MAC).
pub fn legacy_device_id_from_mac(mac: [u8; 6]) -> [u8; 40] {
    const PREFIX: &[u8] = b"StickS3 native Pokewalker port";
    let mut id = [0u8; 40];
    id[..PREFIX.len()].copy_from_slice(PREFIX);
    id[34..40].copy_from_slice(&mac);
    id
}

/// Returns true if `id` belongs to this Stick (either the current binary
/// factory-style ID or a legacy 0.1.x text-prefixed ID with this Stick's MAC).
pub fn is_own_device_id(id: &[u8], mac: [u8; 6]) -> bool {
    id == device_id_from_mac(mac) || id == legacy_device_id_from_mac(mac)
}

pub fn parse_mac(text: &str) -> Option<[u8; 6]> {
    let hex: String = text.chars().filter(|c| !matches!(c, ':' | '-')).collect();
    if hex.len() != 12 {
        return None;
    }
    let mut mac = [0u8; 6];
    for (i, slot) in mac.iter_mut().enumerate() {
        *slot = u8::from_str_radix(&hex[i * 2..i * 2 + 2], 16).ok()?;
    }
    Some(mac)
}
pub fn validate_eeprom(bytes: &[u8]) -> Result<()> {
    ensure!(
        bytes.len() == EEPROM && &bytes[..8] == b"nintendo",
        "Choose a valid Pokéwalker save."
    );
    Ok(())
}
pub fn atomic_write(path: &Path, bytes: &[u8]) -> Result<()> {
    let parent = path
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    fs::create_dir_all(parent)?;
    let mut temp = tempfile::NamedTempFile::new_in(parent)?;
    temp.write_all(bytes)?;
    temp.as_file().sync_all()?;
    #[cfg(windows)]
    for delay_ms in [25, 75] {
        const ERROR_SHARING_VIOLATION: i32 = 32;
        match temp.persist(path) {
            Ok(_) => return Ok(()),
            Err(e)
                if e.error.kind() == std::io::ErrorKind::PermissionDenied
                    || e.error.raw_os_error() == Some(ERROR_SHARING_VIOLATION) =>
            {
                temp = e.file;
                std::thread::sleep(std::time::Duration::from_millis(delay_ms));
            }
            Err(e) => return Err(e.into()),
        }
    }
    temp.persist(path)?;
    Ok(())
}
/// Offline diagnostic reader used by the simulator and CLI; updates do not decode current storage.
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
// Public lumirth/stickwalker SWE1 checkpoints and SWJ1 byte-span journal.
pub fn decode_public(data: &[u8]) -> Result<Vec<u8>> {
    fn header(data: &[u8], at: usize, magic: u32) -> Option<(u32, u32, usize)> {
        let h = data.get(at..at + 28)?;
        let size = u32le(h, 12) as usize;
        let body = data.get(at + 28..at + 28 + size)?;
        (u32le(h, 0) == magic
            && u32le(h, 4) > 0
            && u32le(h, 8) > 0
            && u32le(h, 24) == 0x54494d43
            && crc32fast::hash(&h[..20]) == u32le(h, 20)
            && crc32fast::hash(body) == u32le(h, 16))
        .then_some((u32le(h, 4), u32le(h, 8), size))
    }
    for base in [0, 0x11000] {
        if data.get(base + 24..base + 28) == Some(&0x54494d43u32.to_le_bytes()) {
            ensure!(
                header(data, base, 0x53574531).is_some_and(|h| h.2 == EEPROM),
                "Damaged committed public checkpoint"
            );
        }
    }
    let (generation, mut sequence, base) = [0, 0x11000]
        .into_iter()
        .filter_map(|base| {
            header(data, base, 0x53574531)
                .filter(|h| h.2 == EEPROM)
                .map(|(g, s, _)| (g, s, base))
        })
        .max()
        .context("No committed public Stickwalker save")?;
    let mut image = data[base + 28..base + 28 + EEPROM].to_vec();
    let mut at = 0x22000;
    while at + 28 <= data.len().min(0x62000) {
        if u32le(data, at + 24) != 0x54494d43 {
            break;
        }
        let (g, s, size) = header(data, at, 0x53574a31).context("Corrupt public save journal")?;
        ensure!(
            size > 0 && size <= 4096 && g <= generation,
            "Invalid public save journal"
        );
        if s > sequence {
            ensure!(
                g == generation && s == sequence + 1,
                "Missing public save journal record"
            );
            apply_spans(&mut image, &data[at + 28..at + 28 + size], false)?;
            sequence = s;
        }
        at += (28 + size + 255) & !255;
    }
    validate_eeprom(&image)?;
    Ok(image)
}

#[derive(Debug)]
pub enum PublicPartition {
    StickwalkerSave(EepromImage),
    EmptyOrForeign,
    DamagedSave(anyhow::Error),
}
pub fn classify_public_partition(data: &[u8]) -> PublicPartition {
    let raw = [0, 0x11000].into_iter().any(|at| {
        data.get(at..at + 4) == Some(&0x53574531u32.to_le_bytes())
            || data.get(at + 24..at + 28) == Some(&0x54494d43u32.to_le_bytes())
    }) || data.get(0x22000..0x22004) == Some(&0x53574a31u32.to_le_bytes());
    if !raw {
        return crate::legacy::classify_littlefs(data);
    }
    match decode_public(data).and_then(EepromImage::parse) {
        Ok(image) => PublicPartition::StickwalkerSave(image),
        Err(e) => PublicPartition::DamagedSave(e),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rekey_updates_mirrors_checksums_and_own_records() {
        let mut raw = vec![0u8; EEPROM];
        raw[..8].copy_from_slice(b"nintendo");
        raw[0x00ED + 91] = 0x03; // registered | hasPokemon
        raw[0x01ED + 91] = 0x03;
        raw[0xCC08..0xCC08 + 40].fill(0x55);
        let mut image = EepromImage::parse(raw).unwrap();
        let mac = parse_mac("02:05:00:00:00:01").unwrap();
        let expected = device_id_from_mac(mac);
        assert_eq!(&expected[34..40], &mac);
        assert!(!expected.starts_with(b"StickS3"));

        image.rekey_device_id(mac);
        let bytes = image.bytes();
        assert_eq!(&bytes[0x0083..0x0083 + 40], &expected);
        assert_eq!(&bytes[0x0183..0x0183 + 40], &expected);
        assert_eq!(&bytes[0x00FD..0x00FD + 40], &expected);
        assert_eq!(&bytes[0x01FD..0x01FD + 40], &expected);
        assert_eq!(&bytes[0xCC08..0xCC08 + 40], &expected);
        let id_sum = expected.iter().fold(1u8, |a, &b| a.wrapping_add(b));
        assert_eq!(bytes[0x00AB], id_sum);
        assert_eq!(bytes[0x01AB], id_sum);
        let status_sum = bytes[0x00ED..0x0155]
            .iter()
            .fold(1u8, |a, &b| a.wrapping_add(b));
        assert_eq!(bytes[0x0155], status_sum);
        assert_eq!(bytes[0x0255], status_sum);
    }

    #[test]
    fn own_device_id_accepts_binary_and_legacy_text_for_same_mac() {
        let mac = parse_mac("12:34:56:78:fe:a8").unwrap();
        let other = parse_mac("12:34:56:78:fe:a9").unwrap();
        assert!(is_own_device_id(&device_id_from_mac(mac), mac));
        assert!(is_own_device_id(&legacy_device_id_from_mac(mac), mac));
        assert!(!is_own_device_id(&device_id_from_mac(other), mac));
        assert!(!is_own_device_id(&legacy_device_id_from_mac(other), mac));
        assert!(!is_own_device_id(&[0x42; 40], mac));
    }

    #[test]
    fn device_id_from_mac_matches_firmware_c_implementation() {
        // Golden 40-byte outputs compiled directly from main/main.c pw_host_device_id().
        let cases: [([u8; 6], [u8; 40]); 4] = [
            (
                [0x00, 0x00, 0x00, 0x00, 0x00, 0x00],
                [
                    0x21, 0x56, 0x8e, 0xf6, 0x20, 0x8a, 0x0c, 0x5a, 0x6b, 0xe0, 0x27, 0x82,
                    0x80, 0x71, 0xf8, 0x90, 0xfb, 0xa2, 0xa5, 0x56, 0xd3, 0x76, 0xf2, 0xb2,
                    0xdb, 0x15, 0x02, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                    0x00, 0x00, 0x00, 0x00,
                ],
            ),
            (
                [0x02, 0x05, 0x00, 0x00, 0x00, 0x01],
                [
                    0xc9, 0x3c, 0x26, 0x9d, 0x0e, 0x3f, 0xe9, 0xb5, 0x3a, 0x49, 0x17, 0x08,
                    0x15, 0x72, 0x3d, 0xcc, 0x69, 0x60, 0x95, 0xb9, 0x18, 0xed, 0x01, 0xa8,
                    0x4f, 0x75, 0x8f, 0x63, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x05,
                    0x00, 0x00, 0x00, 0x01,
                ],
            ),
            (
                [0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff],
                [
                    0xdd, 0x32, 0xb9, 0xbe, 0x6d, 0x14, 0x3f, 0x19, 0xcc, 0xfc, 0x30, 0x78,
                    0x74, 0xc6, 0x2e, 0x12, 0x5d, 0x68, 0xce, 0xf9, 0xcc, 0x59, 0x00, 0x0a,
                    0x77, 0xb8, 0xca, 0x48, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xaa, 0xbb,
                    0xcc, 0xdd, 0xee, 0xff,
                ],
            ),
            (
                [0x12, 0x34, 0x56, 0x78, 0xfe, 0xa8],
                [
                    0xbf, 0x59, 0xeb, 0xd3, 0x6c, 0xbd, 0xa8, 0x26, 0x20, 0xe9, 0xea, 0xcd,
                    0x66, 0x2c, 0x94, 0x19, 0x54, 0xb0, 0xb2, 0xfb, 0xe6, 0xf8, 0xaa, 0x01,
                    0x95, 0x50, 0x5b, 0x29, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x12, 0x34,
                    0x56, 0x78, 0xfe, 0xa8,
                ],
            ),
        ];
        for (mac, expected) in cases {
            assert_eq!(device_id_from_mac(mac), expected);
        }
    }
}
