//! Draws reserved for scoring (e2e/heldout.txt): ir_verify will run them but
//! not dump their readings, so a decoder is never debugged on the draws that
//! judge it.

use std::path::Path;

pub struct Heldout {
    pub joint_seeds: Vec<u32>,
    pub streams: Vec<u32>,
}

pub fn load(root: &Path) -> Result<Heldout, String> {
    let path = root.join("e2e/heldout.txt");
    let text = std::fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?;
    let (mut group, mut h) = (String::new(), Heldout { joint_seeds: Vec::new(), streams: Vec::new() });
    for line in text.lines().map(str::trim) {
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        if let Some(name) = line.strip_prefix('[').and_then(|l| l.strip_suffix(']')) {
            group = name.to_string();
            continue;
        }
        for word in line.split_whitespace() {
            let value = match word.strip_prefix("0x") {
                Some(hex) => u32::from_str_radix(hex, 16),
                None => word.parse(),
            }
            .map_err(|e| format!("e2e/heldout.txt: {word}: {e}"))?;
            match group.as_str() {
                "joint_seeds" => h.joint_seeds.push(value),
                "streams" => h.streams.push(value),
                other => return Err(format!("e2e/heldout.txt: unknown group [{other}]")),
            }
        }
    }
    Ok(h)
}

/// Err with the reason if a dump was asked for on a held-out draw.
pub fn check_dump(root: &Path, dumping: bool, stream: u32, joint_seed: u32) -> Result<(), String> {
    if !dumping {
        return Ok(());
    }
    let h = load(root)?;
    if h.streams.contains(&stream) {
        return Err(format!("stream {stream} is held out (e2e/heldout.txt): score on it, debug on another"));
    }
    if h.joint_seeds.contains(&joint_seed) {
        return Err(format!(
            "joint seed {joint_seed:#010x} is held out (e2e/heldout.txt): score on it, debug on another"
        ));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::PathBuf;

    fn root() -> PathBuf {
        PathBuf::from(env!("CARGO_MANIFEST_DIR")).parent().unwrap().to_path_buf()
    }

    #[test]
    fn held_out_draws_are_not_dumped() {
        let h = load(&root()).unwrap();
        assert!(!h.joint_seeds.is_empty() && !h.streams.is_empty());
        assert!(check_dump(&root(), true, h.streams[0], 0x51ed_270b).is_err());
        assert!(check_dump(&root(), true, 0, h.joint_seeds[0]).is_err());
        // Scoring them is the point.
        assert!(check_dump(&root(), false, h.streams[0], h.joint_seeds[0]).is_ok());
        // The draws already debugged stay debuggable.
        assert!(check_dump(&root(), true, 23, 0xd3a2_646c).is_ok());
    }
}
