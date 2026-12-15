//! The on-disk cache contains versioned bundles and, on older installs,
//! directories with a manifest. The manifest must agree with the filename.
use super::{CACHE_LIMIT, Package, Version};
use crate::save::atomic_write;
use anyhow::Result;
use std::{
    collections::BTreeSet,
    fs,
    path::{Path, PathBuf},
    time::SystemTime,
};

struct Entry {
    version: Version,
    path: PathBuf,
    modified: Option<SystemTime>,
    legacy: bool,
}

fn entries(cache: &Path) -> std::io::Result<impl Iterator<Item = Entry>> {
    Ok(fs::read_dir(cache)?.flatten().filter_map(|file| {
        let kind = file.file_type().ok()?;
        let name = file.file_name().into_string().ok()?;
        let path = file.path();
        let stem = if kind.is_file() {
            name.strip_suffix(".swfw")?
        } else if kind.is_dir() && path.join("firmware.json").is_file() {
            &name
        } else {
            return None;
        };
        Some(Entry {
            version: Version::parse(stem).ok()?,
            modified: file.metadata().and_then(|m| m.modified()).ok(),
            legacy: kind.is_dir(),
            path,
        })
    }))
}

impl Package {
    pub(crate) fn store(&self, cache: &Path) -> Result<()> {
        let version = &self.manifest.version;
        let file = cache.join(format!("{version}.swfw"));
        atomic_write(&file, &self.to_swfw_bytes()?)?;

        // Another downloader may still be writing a temporary file here.
        // Only prune completed cache entries. Keep the just-written bundle
        // even if the filesystem gives multiple writes the same timestamp.
        let mut older: Vec<_> = entries(cache)?.filter(|e| e.path != file).collect();
        older.sort_by(|a, b| {
            a.legacy
                .cmp(&b.legacy)
                .then_with(|| b.modified.cmp(&a.modified))
                .then_with(|| b.version.cmp(&a.version))
        });
        let mut kept = BTreeSet::from([version.clone()]);
        for entry in older {
            if kept.len() < CACHE_LIMIT && kept.insert(entry.version) {
                continue;
            }
            if entry.legacy {
                let _ = fs::remove_dir_all(entry.path);
            } else {
                let _ = fs::remove_file(entry.path);
            }
        }
        Ok(())
    }

    // Open each version once at startup. Keep the newest valid package
    // in memory for offline installs, including on a cold launch.
    pub(crate) fn scan_cache(cache: &Path) -> (Vec<Version>, Option<Self>) {
        let Ok(files) = entries(cache) else {
            return Default::default();
        };
        let candidates: BTreeSet<_> = files.map(|e| e.version).collect();
        let mut newest = None;
        let mut available = Vec::new();
        for version in candidates.into_iter().rev() {
            if let Some(pkg) = Self::open_cached(cache, &version) {
                available.push(version);
                newest.get_or_insert(pkg);
            }
        }
        (available, newest)
    }

    pub(crate) fn open_cached(cache: &Path, version: &Version) -> Option<Self> {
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
}
