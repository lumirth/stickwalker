mod archive;
mod cache;

use crate::save::{FLASH, read_limited};
use anyhow::{Context, Result, ensure};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{collections::BTreeMap, path::Path, sync::LazyLock, time::Duration};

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
        let pkg = Self::load(manifest, |name| files.remove(name).context(INVALID_PACKAGE))?;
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
mod tests;
