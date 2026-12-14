use super::{Firmware, FirmwareVersionInfo, Message};
use crate::release::{Catalog, Manifest, Package, Version};
use anyhow::Result;
use std::{
    collections::BTreeMap,
    path::PathBuf,
    sync::mpsc::{self, Receiver, Sender, TryRecvError},
    thread,
};

pub(super) enum Request {
    Background,
    Check,
    Install(async_channel::Sender<()>),
}

type FetchOutput = Result<(Option<Catalog>, Option<Package>)>;

struct Download {
    explicit_check: bool,
    install: Option<async_channel::Sender<()>>,
    result: Receiver<FetchOutput>,
}

pub(super) struct FirmwareUpdates {
    cache: Option<PathBuf>,
    release: Option<Package>,
    catalog: Option<Catalog>,
    cached_versions: Vec<Version>,
    download: Option<Download>,
}

impl FirmwareUpdates {
    pub fn new(cache: Option<PathBuf>) -> Self {
        let cached_versions = cache
            .as_deref()
            .map(Package::cached_versions)
            .unwrap_or_default();
        let release = cache.as_deref().and_then(Package::cached);
        Self {
            cache,
            release,
            catalog: None,
            cached_versions,
            download: None,
        }
    }

    pub fn release(&self) -> Option<&Package> {
        self.release.as_ref()
    }

    pub fn selection(&self) -> Option<Firmware> {
        self.release.as_ref().map(|p| Firmware {
            version: p.manifest.version.clone(),
        })
    }

    pub fn refresh_cached(&mut self) {
        if let Some(dir) = self.cache.as_deref() {
            self.cached_versions = Package::cached_versions(dir);
        }
    }

    pub fn catalog_view(&self) -> Vec<FirmwareVersionInfo> {
        let mut by_ver: BTreeMap<Version, FirmwareVersionInfo> = BTreeMap::new();
        if let Some(catalog) = &self.catalog {
            for entry in &catalog.versions {
                let cached = self.cached_versions.contains(&entry.version)
                    || self
                        .release
                        .as_ref()
                        .is_some_and(|p| p.manifest.version == entry.version);
                by_ver.insert(
                    entry.version.clone(),
                    FirmwareVersionInfo {
                        version: entry.version.clone(),
                        storage: entry.storage.clone(),
                        released: entry.released.clone(),
                        notes: entry.notes.clone(),
                        yanked: entry.yanked,
                        is_latest: entry.version == catalog.latest,
                        cached,
                    },
                );
            }
        }
        for ver in &self.cached_versions {
            by_ver.entry(ver.clone()).or_insert_with(|| {
                let storage = self
                    .cache
                    .as_deref()
                    .and_then(|d| Package::open_cached(d, ver))
                    .map(|p| p.manifest.storage)
                    .unwrap_or_else(|| "SWK6".into());
                let is_latest = self.catalog.is_none()
                    && self
                        .release
                        .as_ref()
                        .is_some_and(|p| &p.manifest.version == ver);
                FirmwareVersionInfo {
                    version: ver.clone(),
                    storage,
                    released: None,
                    notes: None,
                    yanked: false,
                    is_latest,
                    cached: true,
                }
            });
        }
        if let Some(rel) = &self.release {
            by_ver
                .entry(rel.manifest.version.clone())
                .or_insert_with(|| FirmwareVersionInfo {
                    version: rel.manifest.version.clone(),
                    storage: rel.manifest.storage.clone(),
                    released: None,
                    notes: None,
                    yanked: false,
                    is_latest: self.catalog.is_none(),
                    cached: true,
                });
        }
        let mut rows: Vec<_> = by_ver.into_values().collect();
        rows.sort_by(|a, b| b.version.cmp(&a.version));
        rows
    }

    pub fn load_cached(&mut self, version: &Version) -> Option<Package> {
        if let Some(dir) = self.cache.as_deref()
            && let Some(pkg) = Package::open_cached(dir, version)
        {
            let _ = pkg.store(dir);
            self.cached_versions = Package::cached_versions(dir);
            return Some(pkg);
        }
        self.release
            .as_ref()
            .filter(|p| &p.manifest.version == version)
            .cloned()
    }

    pub fn download_version(
        &mut self,
        version: Version,
        ready: async_channel::Sender<std::result::Result<Box<Package>, String>>,
        wake: &Sender<Message>,
    ) {
        if let Some(pkg) = self.load_cached(&version) {
            let _ = ready.try_send(Ok(Box::new(pkg)));
            return;
        }
        let Some(entry) = self
            .catalog
            .as_ref()
            .and_then(|c| c.entry(&version))
            .cloned()
        else {
            let _ = ready.try_send(Err(format!(
                "Firmware {version} isn’t available in the catalog. Refresh or open a local .swfw file."
            )));
            return;
        };
        let cache = self.cache.clone();
        let wake = wake.clone();
        thread::spawn(move || {
            let outcome = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let pkg = Package::download_catalog_entry(&entry)?;
                if let Some(dir) = cache.as_deref()
                    && let Err(error) = pkg.store(dir)
                {
                    eprintln!(
                        "Couldn’t cache firmware {}: {error:#}",
                        pkg.manifest.version
                    );
                }
                Ok::<Package, anyhow::Error>(pkg)
            }))
            .unwrap_or_else(|_| Err(anyhow::anyhow!("Firmware download interrupted")));
            match outcome {
                Ok(pkg) => {
                    let _ = wake.send(Message::VersionCached);
                    let _ = ready.try_send(Ok(Box::new(pkg)));
                }
                Err(error) => {
                    let _ = ready.try_send(Err(error.to_string()));
                }
            }
        });
    }

    pub fn request(
        &mut self,
        reason: Request,
        wake: &Sender<Message>,
        fetch: impl FnOnce(Option<&Manifest>) -> FetchOutput + Send + 'static,
    ) {
        let download = self.download.get_or_insert_with(|| {
            let wake = wake.clone();
            let current = self.release.as_ref().map(|p| p.manifest.clone());
            let cache = self.cache.clone();
            let (sender, result) = mpsc::channel();
            thread::spawn(move || {
                let outcome = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                    let (catalog, package) = fetch(current.as_ref())?;
                    if let (Some(p), Some(dir)) = (&package, cache)
                        && let Err(error) = p.store(&dir)
                    {
                        eprintln!("Couldn’t store firmware for offline use: {error:#}");
                    }
                    Ok((catalog, package))
                }))
                .unwrap_or_else(|_| Err(anyhow::anyhow!("Firmware download interrupted")));
                if sender.send(outcome).is_ok() {
                    let _ = wake.send(Message::FirmwareReady);
                }
            });
            Download {
                explicit_check: false,
                install: None,
                result,
            }
        });
        match reason {
            Request::Background => {}
            Request::Check => download.explicit_check = true,
            Request::Install(reply) => download.install = Some(reply),
        }
    }

    pub fn finish(&mut self) -> Option<(bool, Result<()>)> {
        let result = match self.download.as_ref()?.result.try_recv() {
            Ok(result) => result,
            Err(TryRecvError::Empty) => return None,
            Err(TryRecvError::Disconnected) => {
                Err(anyhow::anyhow!("Firmware download interrupted"))
            }
        };
        let download = self.download.take()?;
        let result = result.and_then(|(catalog, package)| {
            if let Some(cat) = catalog {
                self.catalog = Some(cat);
            }
            if let Some(p) = package {
                self.release = Some(p);
            }
            self.refresh_cached();
            anyhow::ensure!(self.release.is_some(), "No verified firmware available");
            if let Some(reply) = download.install {
                let _ = reply.try_send(());
            }
            Ok(())
        });
        Some((download.explicit_check, result))
    }
}

#[cfg(test)]
mod tests;
