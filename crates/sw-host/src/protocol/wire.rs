pub const STATUS: u8 = 1;
pub const SETTINGS: u8 = 2;
pub const READ: u8 = 3;
pub const WRITE: u8 = 4;
pub const PREPARE: u8 = 5;
pub const IDENTIFY: u8 = 6;
pub const REPORT: u8 = 8; // Opcode 7 is retired.
pub const SAVE_SIZE: usize = 65536;
pub const CHUNK: usize = 4080;

fn completes_image(payload: &[u8]) -> bool {
    let Some((offset, data)) = payload.split_first_chunk::<4>() else {
        return false;
    };
    !data.is_empty()
        && SAVE_SIZE.checked_sub(data.len()) == Some(u32::from_le_bytes(*offset) as usize)
}

pub(crate) fn request_timeout(identified: bool, op: u8, payload: &[u8]) -> std::time::Duration {
    use std::time::Duration;
    if !identified {
        return Duration::from_millis(350);
    }
    match (op, payload) {
        // The final page publishes the whole image before replying. Allow
        // for two block erases and a full image of short program commands.
        (WRITE, page) if completes_image(page) => Duration::from_secs(15),
        // Preparing, resetting, and the first EEPROM page can flush or erase flash.
        (PREPARE, _) | (WRITE, []) | (READ | WRITE, [0, 0, 0, 0, ..]) => Duration::from_secs(10),
        _ => Duration::from_secs(2),
    }
}

pub fn frame(op: u8, sequence: u16, payload: &[u8]) -> Vec<u8> {
    let mut raw = vec![b'S', b'W', 1, op];
    raw.extend(sequence.to_le_bytes());
    raw.extend((payload.len() as u16).to_le_bytes());
    raw.extend(payload);
    raw.extend(crc32fast::hash(&raw).to_le_bytes());
    let mut wire = vec![0xc0];
    for b in raw {
        match b {
            0xc0 => wire.extend([0xdb, 0xdc]),
            0xdb => wire.extend([0xdb, 0xdd]),
            _ => wire.push(b),
        }
    }
    wire.push(0xc0);
    wire
}

#[derive(Default)]
pub struct Decoder {
    bytes: Vec<u8>,
    escape: bool,
    discard: bool,
}
impl Decoder {
    pub fn push(&mut self, b: u8) -> Option<Vec<u8>> {
        if b == 0xc0 {
            let raw = std::mem::take(&mut self.bytes);
            let valid = !self.discard
                && !self.escape
                && raw.len() >= 12
                && raw[..2] == *b"SW"
                && raw[2] == 1
                && raw.len() == 12 + u16::from_le_bytes([raw[6], raw[7]]) as usize
                && crc32fast::hash(&raw[..raw.len() - 4])
                    == u32::from_le_bytes(raw[raw.len() - 4..].try_into().unwrap());
            self.escape = false;
            self.discard = false;
            return valid.then_some(raw);
        }
        if self.discard {
            return None;
        }
        let b = if self.escape {
            self.escape = false;
            match b {
                0xdc => 0xc0,
                0xdd => 0xdb,
                _ => {
                    self.discard = true;
                    return None;
                }
            }
        } else if b == 0xdb {
            self.escape = true;
            return None;
        } else {
            b
        };
        if self.bytes.len() >= 4108 {
            self.discard = true;
        } else {
            self.bytes.push(b);
        }
        None
    }
}
