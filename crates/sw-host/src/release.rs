mod archive;

use crate::save::{FLASH, atomic_write, read_limited};
use anyhow::{Context, Result, ensure};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{collections::BTreeMap, fs, path::Path, sync::LazyLock, time::Duration};

pub use semver::Version;
pub const FEED: &str =
    "https://github.com/lumirth/stickwalker/releases/download/firmware-feed/firmware.json";
pub const CATALOG_FEED: &str =
    "https://github.com/lumirth/stickwalker/releases/download/firmware-feed/versions.json";
pub const CACHE_LIMIT: usize = 5;
const INVALID_PACKAGE: &str = "This firmware package is invalid or damaged. Download it again.";
const INVALID_CATALOG: &str = "Couldn’t read the firmware version catalog.";

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(try_from = "String")]
pub struct AssetName(String);

impl TryFrom<String> for AssetName {
    type Error = &'static str;
    fn try_from(name: String) -> std::result::Result<Self, Self::Error> {
        let stem = name
            .split('.')
            .next()
            .unwrap_or_default()
            .to_ascii_uppercase();
        let reserved = matches!(stem.as_str(), "CON" | "PRN" | "AUX" | "NUL")
            || ((stem.starts_with("COM") || stem.starts_with("LPT"))
                && stem.len() == 4
                && stem.as_bytes()[3].is_ascii_digit());
        if name.is_empty()
            || name.ends_with('.')
            || reserved
            || !name
                .bytes()
                .all(|c| c.is_ascii_alphanumeric() || b"._-".contains(&c))
        {
            return Err("Invalid firmware asset name");
        }
        Ok(Self(name))
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ImageKind {
    Application,
    Bootloader,
    Partitions,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Image {
    pub kind: ImageKind,
    pub offset: usize,
    pub file: AssetName,
    pub sha256: String,
}
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Region {
    pub offset: usize,
    pub size: usize,
}
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Manifest {
    pub schema: u32,
    pub product: String,
    pub version: Version,
    pub storage: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub artwork: Option<String>,
    pub state: Region,
    pub settings: Region,
    pub images: Vec<Image>,
}
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CatalogEntry {
    pub version: Version,
    pub storage: String,
    pub file: AssetName,
    pub sha256: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub released: Option<String>,
    #[serde(default)]
    pub yanked: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub notes: Option<String>,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Catalog {
    pub schema: u32,
    pub latest: Version,
    pub versions: Vec<CatalogEntry>,
}

impl Catalog {
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        let mut catalog: Self = serde_json::from_slice(bytes).context(INVALID_CATALOG)?;
        ensure!(
            catalog.schema == 1 && !catalog.versions.is_empty(),
            INVALID_CATALOG
        );
        for (i, entry) in catalog.versions.iter().enumerate() {
            ensure!(
                entry.sha256.len() == 64 && entry.sha256.bytes().all(|b| b.is_ascii_hexdigit()),
                INVALID_CATALOG
            );
            ensure!(
                !catalog.versions[..i]
                    .iter()
                    .any(|prev| prev.version == entry.version),
                INVALID_CATALOG
            );
        }
        ensure!(
            catalog
                .versions
                .iter()
                .any(|e| e.version == catalog.latest && !e.yanked),
            INVALID_CATALOG
        );
        catalog.versions.sort_by(|a, b| b.version.cmp(&a.version));
        Ok(catalog)
    }

    pub fn entry(&self, version: &Version) -> Option<&CatalogEntry> {
        self.versions.iter().find(|e| &e.version == version)
    }

    pub fn latest_entry(&self) -> Option<&CatalogEntry> {
        self.entry(&self.latest)
    }
}

#[derive(Clone)]
pub struct Package {
    pub manifest: Manifest,
    images: BTreeMap<String, Vec<u8>>,
}
pub fn hash(bytes: &[u8]) -> String {
    format!("{:x}", Sha256::digest(bytes))
}
const MANIFEST_LIMIT: usize = 64 * 1024;
static HTTP: LazyLock<ureq::Agent> = LazyLock::new(|| {
    ureq::Agent::config_builder()
        .https_only(true)
        .timeout_connect(Some(Duration::from_secs(10)))
        .timeout_global(Some(Duration::from_secs(60)))
        .build()
        .new_agent()
});

fn get(url: &str, limit: usize) -> Result<Vec<u8>> {
    Ok(HTTP
        .get(url)
        .header("User-Agent", "Stickwalker Desktop")
        .call()?
        .body_mut()
        .with_config()
        .limit(limit as u64)
        .read_to_vec()?)
}

impl Manifest {
    fn parse(bytes: &[u8]) -> Result<Self> {
        let manifest: Self = serde_json::from_slice(bytes).context(INVALID_PACKAGE)?;
        ensure!(
            manifest.schema == 1 && manifest.product == "StickS3",
            "This firmware package was not built for Stickwalker."
        );
        ensure!(
            manifest
                .artwork
                .as_deref()
                .is_none_or(|a| matches!(a, "placeholder" | "rom")),
            INVALID_PACKAGE
        );
        ensure!(
            manifest.images.len() == 3
                && [
                    ImageKind::Application,
                    ImageKind::Bootloader,
                    ImageKind::Partitions
                ]
                .into_iter()
                .all(|kind| manifest.images.iter().any(|i| i.kind == kind)),
            INVALID_PACKAGE
        );
        for (index, image) in manifest.images.iter().enumerate() {
            let name = &image.file.0;
            ensure!(
                !name.eq_ignore_ascii_case("firmware.json")
                    && !manifest.images[..index]
                        .iter()
                        .any(|i| i.file.0.eq_ignore_ascii_case(name)),
                INVALID_PACKAGE
            );
        }
        Ok(manifest)
    }
}

impl Package {
    pub fn open(path: &Path) -> Result<Self> {
        let bytes = read_limited(path, archive::SWFW_MAX_BYTES)
            .context("Couldn’t open the selected firmware file.")?;
        if archive::is_zip(&bytes) {
            return Self::from_swfw_bytes(&bytes);
        }
        ensure!(bytes.len() <= MANIFEST_LIMIT, INVALID_PACKAGE);
        let manifest = Manifest::parse(&bytes)?;
        let root = path.parent().context("Choose a firmware file.")?;
        Self::load(manifest, |name| {
            read_limited(&root.join(name), FLASH)
                .with_context(|| format!("Couldn’t open {name}. Keep the firmware files together."))
        })
    }

    pub fn from_swfw_bytes(bytes: &[u8]) -> Result<Self> {
        let mut files = archive::read_swfw(bytes)?;
        let manifest_bytes = files.remove("firmware.json").context(INVALID_PACKAGE)?;
        let manifest = Manifest::parse(&manifest_bytes)?;
        let pkg = Self::load(manifest, |name| {
            files.remove(name).context(INVALID_PACKAGE)
        })?;
        ensure!(files.is_empty(), INVALID_PACKAGE);
        Ok(pkg)
    }

    pub fn to_swfw_bytes(&self) -> Result<Vec<u8>> {
        let mut files = self.images.clone();
        let mut manifest_bytes = serde_json::to_vec_pretty(&self.manifest)?;
        manifest_bytes.push(b'\n');
        files.insert("firmware.json".into(), manifest_bytes);
        archive::write_swfw(&files)
    }

    fn load(manifest: Manifest, mut read: impl FnMut(&str) -> Result<Vec<u8>>) -> Result<Self> {
        let images = manifest
            .images
            .iter()
            .map(|image| Ok((image.file.0.clone(), read(&image.file.0)?)))
            .collect::<Result<_>>()?;
        Self { manifest, images }.validate()
    }

    fn validate(self) -> Result<Self> {
        let p = self;
        let m = &p.manifest;
        let mut ranges = Vec::new();
        for region in [&m.state, &m.settings] {
            ensure!(
                region.size > 0
                    && region.offset.is_multiple_of(4096)
                    && region.size.is_multiple_of(4096)
                    && region
                        .offset
                        .checked_add(region.size)
                        .is_some_and(|end| end <= FLASH),
                INVALID_PACKAGE
            );
            ranges.push((region.offset, region.offset + region.size));
        }
        for image in &m.images {
            let bytes = p.image(image)?;
            ensure!(
                hash(bytes).eq_ignore_ascii_case(&image.sha256),
                "Firmware file {} is incomplete or damaged.",
                image.file.0
            );
            let end = image
                .offset
                .checked_add(bytes.len().next_multiple_of(4096))
                .context(INVALID_PACKAGE)?;
            ensure!(
                !bytes.is_empty() && image.offset.is_multiple_of(4096) && end <= FLASH,
                INVALID_PACKAGE
            );
            ranges.push((image.offset, end));
            if image.kind == ImageKind::Application {
                ensure!(
                    bytes.len() >= 208
                        && bytes[0] == 0xe9
                        && bytes[32..36] == 0xabcd5432u32.to_le_bytes(),
                    INVALID_PACKAGE
                );
                ensure!(
                    String::from_utf8_lossy(&bytes[48..80]).trim_end_matches('\0')
                        == m.version.to_string(),
                    INVALID_PACKAGE
                );
            }
        }
        let table = m
            .images
            .iter()
            .find(|i| i.kind == ImageKind::Partitions)
            .context(INVALID_PACKAGE)?;
        let table = p.image(table)?;
        let app = m
            .images
            .iter()
            .find(|i| i.kind == ImageKind::Application)
            .context(INVALID_PACKAGE)?;
        let app_size = p.image(app)?.len();
        ensure!(
            partition(table, "nvs") == Some((m.settings.offset, m.settings.size))
                && partition(table, "walker2") == Some((m.state.offset, m.state.size))
                && partition(table, "factory")
                    .is_some_and(|(at, capacity)| at == app.offset && app_size <= capacity),
            INVALID_PACKAGE
        );
        ranges.sort_unstable();
        ensure!(ranges.windows(2).all(|w| w[0].1 <= w[1].0), INVALID_PACKAGE);
        Ok(p)
    }
    pub fn build(&self) -> String {
        let app = self
            .manifest
            .images
            .iter()
            .find(|i| i.kind == ImageKind::Application)
            .expect("validated package has an application");
        self.images[&app.file.0][176..208]
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect()
    }
    pub fn image(&self, image: &Image) -> Result<&[u8]> {
        self.images
            .get(&image.file.0)
            .map(Vec::as_slice)
            .context(INVALID_PACKAGE)
    }
    /// Store this verified `.swfw` archive atomically and retain up to `CACHE_LIMIT`
    /// most recently used `.swfw` files for offline updates and downgrades.
    pub(super) fn store(&self, cache: &Path) -> Result<()> {
        let file_name = format!("{}.swfw", self.manifest.version);
        let version_str = self.manifest.version.to_string();
        atomic_write(&cache.join(&file_name), &self.to_swfw_bytes()?)?;
        let legacy_dir = cache.join(&version_str);
        if legacy_dir.is_dir() {
            let _ = fs::remove_dir_all(&legacy_dir);
        }
        let mut bundles = Vec::new();
        let mut legacy_dirs = Vec::new();
        for entry in fs::read_dir(cache)? {
            let entry = entry?;
            let path = entry.path();
            let name = entry.file_name().into_string().unwrap_or_default();
            if entry.file_type()?.is_dir() {
                if let Ok(ver) = Version::parse(&name) {
                    let mtime = entry.metadata().and_then(|m| m.modified()).ok();
                    legacy_dirs.push((mtime, ver, path));
                } else {
                    let _ = fs::remove_dir_all(&path);
                }
            } else if let Some(stem) = name.strip_suffix(".swfw")
                && let Ok(ver) = Version::parse(stem)
            {
                let mtime = entry.metadata().and_then(|m| m.modified()).ok();
                bundles.push((mtime, ver, path));
            } else {
                let _ = fs::remove_file(&path);
            }
        }
        bundles.sort_by(|a, b| b.0.cmp(&a.0).then_with(|| b.1.cmp(&a.1)));
        for (_, _, path) in bundles.iter().skip(CACHE_LIMIT) {
            let _ = fs::remove_file(path);
        }
        let keep_legacy = CACHE_LIMIT.saturating_sub(bundles.len().min(CACHE_LIMIT));
        legacy_dirs.sort_by(|a, b| b.0.cmp(&a.0).then_with(|| b.1.cmp(&a.1)));
        for (_, _, path) in legacy_dirs.iter().skip(keep_legacy) {
            let _ = fs::remove_dir_all(path);
        }
        Ok(())
    }

    pub(super) fn cached_versions(cache: &Path) -> Vec<Version> {
        let Ok(entries) = fs::read_dir(cache) else {
            return Vec::new();
        };
        let mut versions = Vec::new();
        for entry in entries.flatten() {
            let Ok(ft) = entry.file_type() else { continue };
            let Ok(name) = entry.file_name().into_string() else {
                continue;
            };
            let candidate = if ft.is_file() {
                name.strip_suffix(".swfw")
                    .and_then(|stem| Version::parse(stem).ok())
                    .map(|ver| (ver, entry.path()))
            } else if ft.is_dir() {
                Version::parse(&name)
                    .ok()
                    .map(|ver| (ver, entry.path().join("firmware.json")))
            } else {
                None
            };
            if let Some((ver, path)) = candidate
                && !versions.contains(&ver)
                && Self::open(&path)
                    .ok()
                    .is_some_and(|p| p.manifest.version == ver)
            {
                versions.push(ver);
            }
        }
        versions.sort_unstable_by(|a, b| b.cmp(a));
        versions
    }

    pub(super) fn open_cached(cache: &Path, version: &Version) -> Option<Self> {
        let swfw = cache.join(format!("{version}.swfw"));
        if swfw.is_file()
            && let Ok(pkg) = Self::open(&swfw)
            && &pkg.manifest.version == version
        {
            return Some(pkg);
        }
        let legacy = cache.join(version.to_string()).join("firmware.json");
        if legacy.is_file()
            && let Ok(pkg) = Self::open(&legacy)
            && &pkg.manifest.version == version
        {
            return Some(pkg);
        }
        None
    }

    pub(super) fn cached(cache: &Path) -> Option<Self> {
        Self::cached_versions(cache)
            .into_iter()
            .find_map(|ver| Self::open_cached(cache, &ver))
    }

    pub(super) fn download_catalog_entry(entry: &CatalogEntry) -> Result<Self> {
        Self::fetch_catalog_entry(entry, get)
    }

    pub(super) fn fetch_catalog_entry(
        entry: &CatalogEntry,
        mut read: impl FnMut(&str, usize) -> Result<Vec<u8>>,
    ) -> Result<Self> {
        let url = format!(
            "https://github.com/lumirth/stickwalker/releases/download/firmware-v{}/{}",
            entry.version, entry.file.0
        );
        let bytes = read(&url, archive::SWFW_MAX_BYTES)?;
        ensure!(
            hash(&bytes).eq_ignore_ascii_case(&entry.sha256),
            "Firmware file {} is incomplete or damaged.",
            entry.file.0
        );
        let pkg = Self::from_swfw_bytes(&bytes)?;
        ensure!(
            pkg.manifest.version == entry.version && pkg.manifest.storage == entry.storage,
            INVALID_PACKAGE
        );
        Ok(pkg)
    }

    pub(super) fn latest_with_catalog(
        current: Option<&Manifest>,
    ) -> Result<(Option<Catalog>, Option<Self>)> {
        Self::fetch_with_catalog(current, get)
    }

    pub(super) fn fetch_with_catalog(
        current: Option<&Manifest>,
        mut read: impl FnMut(&str, usize) -> Result<Vec<u8>>,
    ) -> Result<(Option<Catalog>, Option<Self>)> {
        if let Ok(catalog_bytes) = read(CATALOG_FEED, MANIFEST_LIMIT)
            && let Ok(catalog) = Catalog::parse(&catalog_bytes)
            && let Some(entry) = catalog.latest_entry().cloned()
        {
            if current.is_some_and(|m| m.version == entry.version && m.storage == entry.storage) {
                return Ok((Some(catalog), None));
            }
            let pkg = Self::fetch_catalog_entry(&entry, read)?;
            return Ok((Some(catalog), Some(pkg)));
        }
        let pkg = Self::fetch(current, read)?;
        Ok((None, pkg))
    }

    pub(super) fn fetch(
        current: Option<&Manifest>,
        mut read: impl FnMut(&str, usize) -> Result<Vec<u8>>,
    ) -> Result<Option<Self>> {
        let manifest = Manifest::parse(&read(FEED, MANIFEST_LIMIT)?)?;
        if current == Some(&manifest) {
            return Ok(None);
        }

        let url = format!(
            "https://github.com/lumirth/stickwalker/releases/download/firmware-v{}",
            manifest.version
        );
        Self::load(manifest, |name| read(&format!("{url}/{name}"), FLASH)).map(Some)
    }
}

pub fn partition(table: &[u8], name: &str) -> Option<(usize, usize)> {
    table
        .as_chunks::<32>()
        .0
        .iter()
        .take_while(|e| e[..2] == [0xaa, 0x50])
        .find_map(|e| {
            let label = &e[12..28];
            let length = label.iter().position(|b| *b == 0).unwrap_or(16);
            (label[..length] == *name.as_bytes()).then(|| {
                (
                    u32::from_le_bytes(e[4..8].try_into().unwrap()) as usize,
                    u32::from_le_bytes(e[8..12].try_into().unwrap()) as usize,
                )
            })
        })
}

#[cfg(test)]
mod tests {
    use super::*;
    use flate2::{Compression, write::DeflateEncoder};
    use std::io::Write;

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
        assert_eq!(swfw_bytes, from_legacy.to_swfw_bytes().unwrap(), "must be deterministic");
        let swfw_path = dir.path().join("stickwalker-0.2.0.swfw");
        fs::write(&swfw_path, &swfw_bytes).unwrap();
        let from_swfw = Package::open(&swfw_path).unwrap();
        assert_eq!(from_swfw.manifest, from_legacy.manifest);
        assert_eq!(from_swfw.build(), from_legacy.build());

        // Legacy directory cache still loads cleanly via Package::cached().
        let legacy_cache = tempfile::tempdir().unwrap();
        let legacy_ver = legacy_cache.path().join("0.2.0");
        fs::create_dir_all(&legacy_ver).unwrap();
        for (name, bytes) in &files {
            fs::write(legacy_ver.join(name), bytes).unwrap();
        }
        let cached = Package::cached(legacy_cache.path()).unwrap();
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

        // Valid baseline (STORE and DEFLATE)
        let valid = build_raw_zip(&[
            RawEntry { method: 0, ..entry("bootloader.bin", bl) },
            entry("firmware.json", fw),
            entry("partition-table.bin", pt),
            entry("stickwalker.bin", app),
        ]);
        assert!(Package::from_swfw_bytes(&valid).is_ok());

        // Trailing garbage after EOCD
        let mut trailing = valid.clone();
        trailing.extend_from_slice(b"junk");
        assert!(Package::from_swfw_bytes(&trailing).is_err());

        // Truncated archive
        assert!(Package::from_swfw_bytes(&valid[..valid.len() - 5]).is_err());

        // Path traversal entry
        let traversal = build_raw_zip(&[
            entry("../bootloader.bin", bl),
            entry("firmware.json", fw),
            entry("partition-table.bin", pt),
            entry("stickwalker.bin", app),
        ]);
        assert!(Package::from_swfw_bytes(&traversal).is_err());

        // Symlink entry
        let symlink = build_raw_zip(&[
            RawEntry { ext_attr: 0o120777u32 << 16, ..entry("bootloader.bin", bl) },
            entry("firmware.json", fw),
            entry("partition-table.bin", pt),
            entry("stickwalker.bin", app),
        ]);
        assert!(Package::from_swfw_bytes(&symlink).is_err());

        // Duplicate entry (case-insensitive)
        let dup = build_raw_zip(&[
            entry("bootloader.bin", bl),
            entry("BOOTLOADER.BIN", bl),
            entry("firmware.json", fw),
            entry("stickwalker.bin", app),
        ]);
        assert!(Package::from_swfw_bytes(&dup).is_err());

        // Extra unexpected 5th entry
        let extra = build_raw_zip(&[
            entry("bootloader.bin", bl),
            entry("extra.txt", b"hi"),
            entry("firmware.json", fw),
            entry("partition-table.bin", pt),
            entry("stickwalker.bin", app),
        ]);
        assert!(Package::from_swfw_bytes(&extra).is_err());

        // CRC mismatch
        let bad_crc = build_raw_zip(&[
            RawEntry { override_crc: Some(0xdead_beef), ..entry("bootloader.bin", bl) },
            entry("firmware.json", fw),
            entry("partition-table.bin", pt),
            entry("stickwalker.bin", app),
        ]);
        assert!(Package::from_swfw_bytes(&bad_crc).is_err());

        // Zip bomb: compressed zeros exceeding MANIFEST_LIMIT while lying in header
        let bomb_data = vec![b' '; MANIFEST_LIMIT + 4096];
        let bomb = build_raw_zip(&[
            entry("bootloader.bin", bl),
            RawEntry { override_uncomp: Some(1024), ..entry("firmware.json", &bomb_data) },
            entry("partition-table.bin", pt),
            entry("stickwalker.bin", app),
        ]);
        assert!(Package::from_swfw_bytes(&bomb).is_err());
    }
}
