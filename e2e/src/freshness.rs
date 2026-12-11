//! Refuse to measure binaries older than their sources.
//!
//! build/firmware and e2e/target hold whatever was built last, from any tree.
//! ir_verify compiles the decoder into its host sections but prices CPU and
//! runs the lockstep on build/firmware, so a run can mix two decoders. What
//! builds each binary is listed once, in e2e/sources.txt, which
//! e2e/freshness.py reads too.

use std::path::{Path, PathBuf};
use std::time::SystemTime;

/// The paths of `group` in e2e/sources.txt, and the suffixes that count.
pub fn sources(root: &Path, group: &str) -> Result<(Vec<PathBuf>, Vec<String>), String> {
    let list = root.join("e2e/sources.txt");
    let text = std::fs::read_to_string(&list).map_err(|e| format!("{}: {e}", list.display()))?;
    let (mut current, mut paths, mut suffixes, mut found) = (String::new(), Vec::new(), Vec::new(), false);
    for line in text.lines().map(str::trim) {
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        if let Some(name) = line.strip_prefix('[').and_then(|l| l.strip_suffix(']')) {
            current = name.to_string();
            found |= current == group;
        } else if current == "suffixes" {
            suffixes.extend(line.split_whitespace().map(str::to_string));
        } else if current == group {
            paths.extend(line.split_whitespace().map(|p| root.join(p)));
        }
    }
    if !found {
        return Err(format!("e2e/sources.txt has no [{group}] group"));
    }
    Ok((paths, suffixes))
}

/// The newest source file under `paths` (with one of `suffixes`) changed after `built`.
pub fn newer_than(built: SystemTime, paths: &[PathBuf], suffixes: &[String]) -> Option<PathBuf> {
    let mut newest: Option<(SystemTime, PathBuf)> = None;
    let mut stack: Vec<PathBuf> = paths.to_vec();
    while let Some(path) = stack.pop() {
        let Ok(meta) = std::fs::metadata(&path) else { continue };
        if meta.is_dir() {
            if let Ok(entries) = std::fs::read_dir(&path) {
                stack.extend(entries.filter_map(|e| e.ok()).map(|e| e.path()));
            }
            continue;
        }
        let counts = path.extension().and_then(|e| e.to_str())
            .is_some_and(|ext| suffixes.iter().any(|s| s.strip_prefix('.') == Some(ext)));
        let Ok(modified) = meta.modified() else { continue };
        if counts && modified > built && newest.as_ref().is_none_or(|(t, _)| modified > *t) {
            newest = Some((modified, path));
        }
    }
    newest.map(|(_, p)| p)
}

/// Err with the reason if `binary` is older than a source of `group`, unless
/// STICK_ALLOW_STALE=1.
pub fn check(root: &Path, binary: &Path, group: &str) -> Result<(), String> {
    if crate::knobs::var("STICK_ALLOW_STALE").as_deref() == Ok("1") {
        return Ok(());
    }
    let built = std::fs::metadata(binary).and_then(|m| m.modified())
        .map_err(|e| format!("{}: {e}", binary.display()))?;
    let (paths, suffixes) = sources(root, group)?;
    match newer_than(built, &paths, &suffixes) {
        None => Ok(()),
        Some(source) => Err(format!(
            "{} is older than {}; rebuild it (or STICK_ALLOW_STALE=1 to run anyway)",
            binary.display(),
            source.strip_prefix(root).unwrap_or(&source).display()
        )),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    #[test]
    fn a_source_edited_after_the_build_is_named() {
        let root = PathBuf::from(env!("CARGO_MANIFEST_DIR")).parent().unwrap().to_path_buf();
        let (paths, suffixes) = sources(&root, "firmware").unwrap();
        assert!(paths.iter().any(|p| p.ends_with("main")));
        let decoder = root.join("main/infrared/infrared_decoder.c");
        let edited = std::fs::metadata(&decoder).unwrap().modified().unwrap();
        // Firmware built a second before the decoder's last edit is stale, and
        // the edit is what makes it so.
        let found = newer_than(edited - Duration::from_secs(1), &paths, &suffixes).unwrap();
        assert!(std::fs::metadata(&found).unwrap().modified().unwrap() >= edited);
        // Built after every edit: fresh.
        assert_eq!(newer_than(SystemTime::now() + Duration::from_secs(3600), &paths, &suffixes), None);
    }

    #[test]
    fn everything_the_build_script_reads_is_listed() {
        let root = PathBuf::from(env!("CARGO_MANIFEST_DIR")).parent().unwrap().to_path_buf();
        let (paths, _) = sources(&root, "ir_verify").unwrap();
        for watched in include_str!(concat!(env!("OUT_DIR"), "/watched.txt")).lines() {
            assert!(
                paths.iter().any(|p| Path::new(watched).starts_with(p)),
                "e2e/build.rs reads {watched}, which no [ir_verify] path in e2e/sources.txt covers: \
                 add it there, or ir_verify runs stale after it changes"
            );
        }
    }

    #[test]
    fn every_group_ir_verify_checks_is_listed() {
        let root = PathBuf::from(env!("CARGO_MANIFEST_DIR")).parent().unwrap().to_path_buf();
        for group in ["firmware", "ir_verify"] {
            assert!(!sources(&root, group).unwrap().0.is_empty(), "{group}");
        }
    }
}
