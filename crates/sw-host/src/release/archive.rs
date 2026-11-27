use super::{AssetName, INVALID_PACKAGE, MANIFEST_LIMIT};
use crate::save::FLASH;
use anyhow::{Result, bail, ensure};
use flate2::{Compression, read::DeflateDecoder, write::DeflateEncoder};
use std::{
    collections::BTreeMap,
    io::{Read, Write},
};

const LOCAL_SIG: u32 = 0x0403_4b50;
const CD_SIG: u32 = 0x0201_4b50;
const EOCD_SIG: u32 = 0x0605_4b50;
const METHOD_STORE: u16 = 0;
const METHOD_DEFLATE: u16 = 8;
const DOS_TIME_FIXED: u16 = 0x0000;
const DOS_DATE_FIXED: u16 = 0x0021; // 1980-01-01
const UNIX_FILE_ATTR: u32 = 0o100644 << 16;
const MAX_ENTRIES: usize = 4;

pub const SWFW_MAX_BYTES: usize = FLASH + MANIFEST_LIMIT + 65_536;

pub fn is_zip(bytes: &[u8]) -> bool {
    bytes.starts_with(b"PK\x03\x04")
}

fn u16le(buf: &[u8], at: usize) -> Result<u16> {
    let slice = buf
        .get(at..at + 2)
        .ok_or_else(|| anyhow::anyhow!(INVALID_PACKAGE))?;
    Ok(u16::from_le_bytes(slice.try_into().unwrap()))
}

fn u32le(buf: &[u8], at: usize) -> Result<u32> {
    let slice = buf
        .get(at..at + 4)
        .ok_or_else(|| anyhow::anyhow!(INVALID_PACKAGE))?;
    Ok(u32::from_le_bytes(slice.try_into().unwrap()))
}

/// Strict, bounded `.swfw` ZIP reader hardened against zip bombs, path traversal,
/// symlinks, duplicate entries, overlapping local records, and trailing garbage.
pub fn read_swfw(bytes: &[u8]) -> Result<BTreeMap<String, Vec<u8>>> {
    ensure!(
        bytes.len() >= 22 && bytes.len() <= SWFW_MAX_BYTES && is_zip(bytes),
        INVALID_PACKAGE
    );
    let eocd_at = bytes.len() - 22;
    ensure!(u32le(bytes, eocd_at)? == EOCD_SIG, INVALID_PACKAGE);
    let disk = u16le(bytes, eocd_at + 4)?;
    let cd_disk = u16le(bytes, eocd_at + 6)?;
    let entries_disk = u16le(bytes, eocd_at + 8)?;
    let entries_total = u16le(bytes, eocd_at + 10)?;
    let cd_size = u32le(bytes, eocd_at + 12)?;
    let cd_offset = u32le(bytes, eocd_at + 16)?;
    let comment_len = u16le(bytes, eocd_at + 20)?;
    ensure!(
        disk == 0
            && cd_disk == 0
            && comment_len == 0
            && entries_disk == entries_total
            && usize::from(entries_total) == MAX_ENTRIES
            && cd_size != u32::MAX
            && cd_offset != u32::MAX,
        INVALID_PACKAGE
    );
    let cd_start = cd_offset as usize;
    let cd_end = cd_start
        .checked_add(cd_size as usize)
        .ok_or_else(|| anyhow::anyhow!(INVALID_PACKAGE))?;
    ensure!(cd_end == eocd_at, INVALID_PACKAGE);

    let mut entries = BTreeMap::new();
    let mut seen_lower = Vec::with_capacity(MAX_ENTRIES);
    let mut spans: Vec<(usize, usize)> = Vec::with_capacity(MAX_ENTRIES);
    let mut pos = cd_start;

    for _ in 0..entries_total {
        ensure!(
            pos.checked_add(46).is_some_and(|end| end <= cd_end)
                && u32le(bytes, pos)? == CD_SIG,
            INVALID_PACKAGE
        );
        let flags = u16le(bytes, pos + 8)?;
        let method = u16le(bytes, pos + 10)?;
        let expected_crc = u32le(bytes, pos + 16)?;
        let comp_size = u32le(bytes, pos + 20)?;
        let uncomp_size = u32le(bytes, pos + 24)?;
        let name_len = usize::from(u16le(bytes, pos + 28)?);
        let extra_len = usize::from(u16le(bytes, pos + 30)?);
        let comment_len = usize::from(u16le(bytes, pos + 32)?);
        let entry_disk = u16le(bytes, pos + 34)?;
        let ext_attr = u32le(bytes, pos + 38)?;
        let local_offset = u32le(bytes, pos + 42)?;

        ensure!(
            (flags & 0x0009) == 0 // Reject encrypted (bit 0) and data-descriptor (bit 3) entries
                && (method == METHOD_STORE || method == METHOD_DEFLATE)
                && entry_disk == 0
                && comp_size != u32::MAX
                && uncomp_size != u32::MAX
                && local_offset != u32::MAX,
            INVALID_PACKAGE
        );
        let unix_type = (ext_attr >> 16) & 0o170000;
        ensure!(
            unix_type != 0o120000 && unix_type != 0o040000,
            INVALID_PACKAGE
        );

        let name_start = pos + 46;
        let name_end = name_start
            .checked_add(name_len)
            .ok_or_else(|| anyhow::anyhow!(INVALID_PACKAGE))?;
        let next_pos = name_end
            .checked_add(extra_len)
            .and_then(|v| v.checked_add(comment_len))
            .ok_or_else(|| anyhow::anyhow!(INVALID_PACKAGE))?;
        ensure!(next_pos <= cd_end, INVALID_PACKAGE);

        let name = std::str::from_utf8(&bytes[name_start..name_end])
            .map_err(|_| anyhow::anyhow!(INVALID_PACKAGE))?;
        ensure!(
            name == "firmware.json" || AssetName::try_from(name.to_owned()).is_ok(),
            INVALID_PACKAGE
        );
        let lower = name.to_ascii_lowercase();
        ensure!(!seen_lower.contains(&lower), INVALID_PACKAGE);
        seen_lower.push(lower);

        let limit = if name == "firmware.json" {
            MANIFEST_LIMIT
        } else {
            FLASH
        };
        let uncomp_len = uncomp_size as usize;
        let comp_len = comp_size as usize;
        ensure!(uncomp_len <= limit && comp_len <= SWFW_MAX_BYTES, INVALID_PACKAGE);

        // Validate matching local file header.
        let lh = local_offset as usize;
        ensure!(
            lh.checked_add(30).is_some_and(|end| end <= cd_start)
                && u32le(bytes, lh)? == LOCAL_SIG
                && u16le(bytes, lh + 6)? == flags
                && u16le(bytes, lh + 8)? == method
                && u32le(bytes, lh + 14)? == expected_crc
                && u32le(bytes, lh + 18)? == comp_size
                && u32le(bytes, lh + 22)? == uncomp_size,
            INVALID_PACKAGE
        );
        let lh_name_len = usize::from(u16le(bytes, lh + 26)?);
        let lh_extra_len = usize::from(u16le(bytes, lh + 28)?);
        let lh_name_end = lh
            .checked_add(30)
            .and_then(|v| v.checked_add(lh_name_len))
            .ok_or_else(|| anyhow::anyhow!(INVALID_PACKAGE))?;
        let data_start = lh_name_end
            .checked_add(lh_extra_len)
            .ok_or_else(|| anyhow::anyhow!(INVALID_PACKAGE))?;
        let data_end = data_start
            .checked_add(comp_len)
            .ok_or_else(|| anyhow::anyhow!(INVALID_PACKAGE))?;
        ensure!(
            data_end <= cd_start && &bytes[lh + 30..lh_name_end] == name.as_bytes(),
            INVALID_PACKAGE
        );
        spans.push((lh, data_end));

        let payload = &bytes[data_start..data_end];
        let decoded = match method {
            METHOD_STORE => {
                ensure!(comp_len == uncomp_len, INVALID_PACKAGE);
                payload.to_vec()
            }
            METHOD_DEFLATE => {
                let mut out = Vec::with_capacity(uncomp_len.min(64 * 1024));
                let mut decoder = DeflateDecoder::new(payload).take(limit as u64 + 1);
                decoder
                    .read_to_end(&mut out)
                    .map_err(|_| anyhow::anyhow!(INVALID_PACKAGE))?;
                ensure!(out.len() == uncomp_len && out.len() <= limit, INVALID_PACKAGE);
                out
            }
            _ => bail!(INVALID_PACKAGE),
        };
        ensure!(crc32fast::hash(&decoded) == expected_crc, INVALID_PACKAGE);
        entries.insert(name.to_owned(), decoded);
        pos = next_pos;
    }

    ensure!(pos == cd_end, INVALID_PACKAGE);
    spans.sort_unstable();
    // Require exact non-overlapping coverage of [0, cd_start) with no hidden gaps.
    let mut cursor = 0usize;
    for (start, end) in spans {
        ensure!(start == cursor, INVALID_PACKAGE);
        cursor = end;
    }
    ensure!(cursor == cd_start && entries.contains_key("firmware.json"), INVALID_PACKAGE);
    Ok(entries)
}

/// Deterministic DEFLATE `.swfw` ZIP writer (fixed 1980-01-01 timestamp, sorted entries,
/// Unix 0644 mode), byte-compatible with `tools/package.py`.
pub fn write_swfw(files: &BTreeMap<String, Vec<u8>>) -> Result<Vec<u8>> {
    ensure!(files.len() == MAX_ENTRIES, INVALID_PACKAGE);
    let mut out = Vec::new();
    let mut central = Vec::new();

    for (name, data) in files {
        let name_bytes = name.as_bytes();
        ensure!(
            name_bytes.len() <= u16::MAX as usize && data.len() <= u32::MAX as usize,
            INVALID_PACKAGE
        );
        let crc = crc32fast::hash(data);
        let mut encoder = DeflateEncoder::new(Vec::new(), Compression::best());
        encoder.write_all(data)?;
        let compressed = encoder.finish()?;
        ensure!(compressed.len() <= u32::MAX as usize, INVALID_PACKAGE);

        let local_offset = u32::try_from(out.len()).map_err(|_| anyhow::anyhow!(INVALID_PACKAGE))?;
        let comp_len = compressed.len() as u32;
        let uncomp_len = data.len() as u32;
        let name_len = name_bytes.len() as u16;

        // Local file header
        out.extend_from_slice(&LOCAL_SIG.to_le_bytes());
        out.extend_from_slice(&20u16.to_le_bytes()); // version needed
        out.extend_from_slice(&0u16.to_le_bytes()); // flags
        out.extend_from_slice(&METHOD_DEFLATE.to_le_bytes());
        out.extend_from_slice(&DOS_TIME_FIXED.to_le_bytes());
        out.extend_from_slice(&DOS_DATE_FIXED.to_le_bytes());
        out.extend_from_slice(&crc.to_le_bytes());
        out.extend_from_slice(&comp_len.to_le_bytes());
        out.extend_from_slice(&uncomp_len.to_le_bytes());
        out.extend_from_slice(&name_len.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes()); // extra len
        out.extend_from_slice(name_bytes);
        out.extend_from_slice(&compressed);

        // Central directory record
        central.extend_from_slice(&CD_SIG.to_le_bytes());
        central.extend_from_slice(&((3u16 << 8) | 20u16).to_le_bytes()); // Unix + 2.0
        central.extend_from_slice(&20u16.to_le_bytes()); // version needed
        central.extend_from_slice(&0u16.to_le_bytes()); // flags
        central.extend_from_slice(&METHOD_DEFLATE.to_le_bytes());
        central.extend_from_slice(&DOS_TIME_FIXED.to_le_bytes());
        central.extend_from_slice(&DOS_DATE_FIXED.to_le_bytes());
        central.extend_from_slice(&crc.to_le_bytes());
        central.extend_from_slice(&comp_len.to_le_bytes());
        central.extend_from_slice(&uncomp_len.to_le_bytes());
        central.extend_from_slice(&name_len.to_le_bytes());
        central.extend_from_slice(&0u16.to_le_bytes()); // extra len
        central.extend_from_slice(&0u16.to_le_bytes()); // comment len
        central.extend_from_slice(&0u16.to_le_bytes()); // disk start
        central.extend_from_slice(&0u16.to_le_bytes()); // internal attrs
        central.extend_from_slice(&UNIX_FILE_ATTR.to_le_bytes());
        central.extend_from_slice(&local_offset.to_le_bytes());
        central.extend_from_slice(name_bytes);
    }

    let cd_offset = u32::try_from(out.len()).map_err(|_| anyhow::anyhow!(INVALID_PACKAGE))?;
    let cd_size = u32::try_from(central.len()).map_err(|_| anyhow::anyhow!(INVALID_PACKAGE))?;
    let count = files.len() as u16;
    out.extend_from_slice(&central);

    // End of central directory record
    out.extend_from_slice(&EOCD_SIG.to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes()); // disk
    out.extend_from_slice(&0u16.to_le_bytes()); // cd disk
    out.extend_from_slice(&count.to_le_bytes());
    out.extend_from_slice(&count.to_le_bytes());
    out.extend_from_slice(&cd_size.to_le_bytes());
    out.extend_from_slice(&cd_offset.to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes()); // comment len
    Ok(out)
}
