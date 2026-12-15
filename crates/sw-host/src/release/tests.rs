use super::*;
use flate2::{Compression, write::DeflateEncoder};
use std::{fs, io::Write};

fn sample_files(version: &str, artwork: Option<&str>) -> BTreeMap<String, Vec<u8>> {
    let mut app = vec![0; 208];
    app[0] = 0xe9;
    app[32..36].copy_from_slice(&0xabcd5432u32.to_le_bytes());
    app[48..48 + version.len()].copy_from_slice(version.as_bytes());
    let mut table = Vec::new();
    for (name, at, size) in [
        ("nvs", 0x9000u32, 0x6000u32),
        ("factory", 0x10000, 0x200000),
        ("walker2", 0x610000, 0x1f0000),
    ] {
        let mut row = [0; 32];
        row[..2].copy_from_slice(&[0xaa, 0x50]);
        row[4..8].copy_from_slice(&at.to_le_bytes());
        row[8..12].copy_from_slice(&size.to_le_bytes());
        row[12..12 + name.len()].copy_from_slice(name.as_bytes());
        table.extend(row);
    }
    let mut files = BTreeMap::new();
    let mut images = Vec::new();
    for (kind, name, offset, bytes) in [
        ("bootloader", "bootloader.bin", 0, vec![0xe9, 0x01, 0x02]),
        ("partitions", "partition-table.bin", 0x8000, table),
        ("application", "stickwalker.bin", 0x10000, app),
    ] {
        images.push(serde_json::json!({
            "kind": kind,
            "offset": offset,
            "file": name,
            "sha256": hash(&bytes),
        }));
        files.insert(name.to_owned(), bytes);
    }
    let mut manifest = serde_json::json!({
        "schema": 1,
        "product": "StickS3",
        "version": version,
        "storage": "SWK6",
        "state": {"offset": 0x610000, "size": 0x1f0000},
        "settings": {"offset": 0x9000, "size": 0x6000},
        "images": images,
    });
    if let Some(art) = artwork {
        manifest["artwork"] = serde_json::Value::String(art.to_owned());
    }
    let mut manifest_bytes = serde_json::to_vec_pretty(&manifest).unwrap();
    manifest_bytes.push(b'\n');
    files.insert("firmware.json".to_owned(), manifest_bytes);
    files
}

struct RawEntry<'a> {
    name: &'a str,
    data: &'a [u8],
    method: u16,
    ext_attr: u32,
    override_crc: Option<u32>,
    override_uncomp: Option<u32>,
}

fn build_raw_zip(entries: &[RawEntry<'_>]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut cd = Vec::new();
    for entry in entries {
        let crc = entry
            .override_crc
            .unwrap_or_else(|| crc32fast::hash(entry.data));
        let comp = if entry.method == 8 {
            let mut enc = DeflateEncoder::new(Vec::new(), Compression::best());
            enc.write_all(entry.data).unwrap();
            enc.finish().unwrap()
        } else {
            entry.data.to_vec()
        };
        let uncomp = entry.override_uncomp.unwrap_or(entry.data.len() as u32);
        let local_off = out.len() as u32;
        let nb = entry.name.as_bytes();
        out.extend_from_slice(&0x0403_4b50u32.to_le_bytes());
        out.extend_from_slice(&20u16.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out.extend_from_slice(&entry.method.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out.extend_from_slice(&0x0021u16.to_le_bytes());
        out.extend_from_slice(&crc.to_le_bytes());
        out.extend_from_slice(&(comp.len() as u32).to_le_bytes());
        out.extend_from_slice(&uncomp.to_le_bytes());
        out.extend_from_slice(&(nb.len() as u16).to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out.extend_from_slice(nb);
        out.extend_from_slice(&comp);

        cd.extend_from_slice(&0x0201_4b50u32.to_le_bytes());
        cd.extend_from_slice(&((3u16 << 8) | 20u16).to_le_bytes());
        cd.extend_from_slice(&20u16.to_le_bytes());
        cd.extend_from_slice(&0u16.to_le_bytes());
        cd.extend_from_slice(&entry.method.to_le_bytes());
        cd.extend_from_slice(&0u16.to_le_bytes());
        cd.extend_from_slice(&0x0021u16.to_le_bytes());
        cd.extend_from_slice(&crc.to_le_bytes());
        cd.extend_from_slice(&(comp.len() as u32).to_le_bytes());
        cd.extend_from_slice(&uncomp.to_le_bytes());
        cd.extend_from_slice(&(nb.len() as u16).to_le_bytes());
        cd.extend_from_slice(&0u16.to_le_bytes());
        cd.extend_from_slice(&0u16.to_le_bytes());
        cd.extend_from_slice(&0u16.to_le_bytes());
        cd.extend_from_slice(&0u16.to_le_bytes());
        cd.extend_from_slice(&entry.ext_attr.to_le_bytes());
        cd.extend_from_slice(&local_off.to_le_bytes());
        cd.extend_from_slice(nb);
    }
    let cd_off = out.len() as u32;
    let cd_size = cd.len() as u32;
    out.extend_from_slice(&cd);
    out.extend_from_slice(&0x0605_4b50u32.to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes());
    out.extend_from_slice(&(entries.len() as u16).to_le_bytes());
    out.extend_from_slice(&(entries.len() as u16).to_le_bytes());
    out.extend_from_slice(&cd_size.to_le_bytes());
    out.extend_from_slice(&cd_off.to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes());
    out
}

#[test]
fn asset_names_are_single_portable_url_segments() {
    for name in [
        "C:foo",
        "../bin",
        "sub\\x",
        "x?file",
        "x#fragment",
        "CON.bin",
        ".",
        "..",
        "image.",
        "%2f",
    ] {
        assert!(AssetName::try_from(name.to_owned()).is_err(), "{name}");
    }
    assert!(AssetName::try_from("partition-table_1.bin".to_owned()).is_ok());
}

#[test]
fn swfw_roundtrip_and_legacy_fallback() {
    let dir = tempfile::tempdir().unwrap();
    let files = sample_files("0.2.0", Some("rom"));
    for (name, bytes) in &files {
        fs::write(dir.path().join(name), bytes).unwrap();
    }
    let from_legacy = Package::open(&dir.path().join("firmware.json")).unwrap();
    assert_eq!(from_legacy.manifest.version, Version::new(0, 2, 0));
    assert_eq!(from_legacy.manifest.artwork.as_deref(), Some("rom"));

    let swfw_bytes = from_legacy.to_swfw_bytes().unwrap();
    assert_eq!(
        swfw_bytes,
        from_legacy.to_swfw_bytes().unwrap(),
        "must be deterministic"
    );
    let swfw_path = dir.path().join("stickwalker-0.2.0.swfw");
    fs::write(&swfw_path, &swfw_bytes).unwrap();
    let from_swfw = Package::open(&swfw_path).unwrap();
    assert_eq!(from_swfw.manifest, from_legacy.manifest);
    assert_eq!(from_swfw.build(), from_legacy.build());

    let legacy_cache = tempfile::tempdir().unwrap();
    let legacy_ver = legacy_cache.path().join("0.2.0");
    fs::create_dir_all(&legacy_ver).unwrap();
    for (name, bytes) in &files {
        fs::write(legacy_ver.join(name), bytes).unwrap();
    }
    let cached = Package::scan_cache(legacy_cache.path()).1.unwrap();
    assert_eq!(cached.manifest.version, Version::new(0, 2, 0));
}

#[test]
fn swfw_rejects_adversarial_zips() {
    let files = sample_files("0.2.0", Some("placeholder"));
    let fw = files["firmware.json"].as_slice();
    let bl = files["bootloader.bin"].as_slice();
    let pt = files["partition-table.bin"].as_slice();
    let app = files["stickwalker.bin"].as_slice();
    let reg = 0o100644u32 << 16;
    let entry = |name, data| RawEntry {
        name,
        data,
        method: 8,
        ext_attr: reg,
        override_crc: None,
        override_uncomp: None,
    };

    let valid = build_raw_zip(&[
        RawEntry {
            method: 0,
            ..entry("bootloader.bin", bl)
        },
        entry("firmware.json", fw),
        entry("partition-table.bin", pt),
        entry("stickwalker.bin", app),
    ]);
    assert!(Package::from_swfw_bytes(&valid).is_ok());

    let mut trailing = valid.clone();
    trailing.extend_from_slice(b"junk");
    assert!(Package::from_swfw_bytes(&trailing).is_err());

    assert!(Package::from_swfw_bytes(&valid[..valid.len() - 5]).is_err());

    let traversal = build_raw_zip(&[
        entry("../bootloader.bin", bl),
        entry("firmware.json", fw),
        entry("partition-table.bin", pt),
        entry("stickwalker.bin", app),
    ]);
    assert!(Package::from_swfw_bytes(&traversal).is_err());

    let symlink = build_raw_zip(&[
        RawEntry {
            ext_attr: 0o120777u32 << 16,
            ..entry("bootloader.bin", bl)
        },
        entry("firmware.json", fw),
        entry("partition-table.bin", pt),
        entry("stickwalker.bin", app),
    ]);
    assert!(Package::from_swfw_bytes(&symlink).is_err());

    let dup = build_raw_zip(&[
        entry("bootloader.bin", bl),
        entry("BOOTLOADER.BIN", bl),
        entry("firmware.json", fw),
        entry("stickwalker.bin", app),
    ]);
    assert!(Package::from_swfw_bytes(&dup).is_err());

    let extra = build_raw_zip(&[
        entry("bootloader.bin", bl),
        entry("extra.txt", b"hi"),
        entry("firmware.json", fw),
        entry("partition-table.bin", pt),
        entry("stickwalker.bin", app),
    ]);
    assert!(Package::from_swfw_bytes(&extra).is_err());

    let bad_crc = build_raw_zip(&[
        RawEntry {
            override_crc: Some(0xdead_beef),
            ..entry("bootloader.bin", bl)
        },
        entry("firmware.json", fw),
        entry("partition-table.bin", pt),
        entry("stickwalker.bin", app),
    ]);
    assert!(Package::from_swfw_bytes(&bad_crc).is_err());

    let bomb_data = vec![b' '; MANIFEST_LIMIT + 4096];
    let bomb = build_raw_zip(&[
        entry("bootloader.bin", bl),
        RawEntry {
            override_uncomp: Some(1024),
            ..entry("firmware.json", &bomb_data)
        },
        entry("partition-table.bin", pt),
        entry("stickwalker.bin", app),
    ]);
    assert!(Package::from_swfw_bytes(&bomb).is_err());
}
