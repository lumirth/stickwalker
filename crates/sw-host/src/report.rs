//! The Stick keeps one attempt in RAM. STATUS names that attempt and
//! every subsequent USB page is conditional on the same start time.
use crate::{protocol, usb};
use anyhow::{Context, Result, ensure};
use serde::Serialize;

use protocol::swir::{self, Kind, MAX_BYTES, SHORT, u16le, u32le};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize)]
pub struct Summary {
    pub start_us: u64,
    pub size: u32,
    pub duration_us: u32,
    pub sent: u16,
    pub received: u16,
    pub idle: u16,
    pub invalid: u16,
    pub flags: u8,
    pub result: u8,
    pub fault: u8,
}

impl Summary {
    pub(crate) fn parse(bytes: &[u8]) -> Option<Self> {
        let b = bytes.get(..32)?;
        if &b[..5] != b"SWIR\x01" {
            return None;
        }
        let size = u32le(&b[16..]);
        if size != 0 && !(88..=MAX_BYTES).contains(&(size as usize)) {
            return None;
        }
        Some(Self {
            flags: b[5],
            result: b[6],
            fault: b[7],
            start_us: u64::from_le_bytes(b[8..16].try_into().unwrap()),
            size,
            duration_us: u32le(&b[20..]),
            sent: u16le(&b[24..]),
            received: u16le(&b[26..]),
            idle: u16le(&b[28..]),
            invalid: u16le(&b[30..]),
        })
    }

    pub fn outcome(&self) -> &'static str {
        if self.size == 0 {
            return "No attempt since power-on";
        }
        if self.flags & 2 != 0 {
            return if self.fault == 0 {
                "Saved on this Stick"
            } else {
                "Saved here, final reply failed"
            };
        }
        if self.flags & 16 != 0 {
            return if self.fault == 8 {
                "Save failed here, check partner"
            } else {
                "Check the other device"
            };
        }
        if self.fault != 0 {
            return match self.fault {
                1 => "Clock unavailable",
                2 => "Emitter power unavailable",
                3 => "Transmitter unavailable",
                4 => "G5 unavailable",
                5 => "Couldn’t calibrate G5",
                6 => "Couldn’t start transmission",
                7 => "Transmitter timed out",
                8 => "Couldn’t save the exchange",
                9 => "G5 stayed low during recharge",
                _ => "Device error",
            };
        }
        match self.result {
            0 => "Cancelled",
            1 => "No response",
            2 => "Connection error",
            3 => "Rejected",
            4 => "No Pokémon",
            5 => "Already met this walker",
            6 => "Event already received",
            7 => "Event not received",
            8 => "Receive overflow",
            _ => "Unrecognized result",
        }
    }

    fn download(self, mut page: impl FnMut(&[u8]) -> Result<Vec<u8>>) -> Result<Vec<u8>> {
        let size = self.size as usize;
        ensure!((88..=MAX_BYTES).contains(&size), "{SHORT}");
        let mut data = Vec::with_capacity(size);
        while data.len() < size {
            let mut request = self.start_us.to_le_bytes().to_vec();
            request.extend((data.len() as u32).to_le_bytes());
            let bytes = page(&request)
                .context("Couldn’t read this attempt. Reopen Diagnostics to get the latest one.")?;
            ensure!(
                !bytes.is_empty() && bytes.len() <= size - data.len(),
                "{SHORT}"
            );
            data.extend(bytes);
        }
        ensure!(Self::parse(&data) == Some(self), "{SHORT}");
        Ok(data)
    }
}

pub(crate) fn export(
    session: &mut protocol::Session,
    info: &usb::Info,
    summary: Summary,
) -> Result<String> {
    let data = summary.download(|p| session.request(protocol::REPORT, p))?;
    render(&data, &info.version, &info.build)
}

#[derive(Serialize)]
struct Report<'a> {
    format: u8,
    firmware: &'a str,
    build: &'a str,
    summary: Summary,
    outcome: &'static str,
    millivolts: u16,
    heap_free: u32,
    stack_free: u32,
    socket: Option<Socket>,
    calibration: Vec<Query>,
    initial: Setting,
    turns: Vec<Turn<'a>>,
    last: Setting,
    listen: u16,
    after: u16,
    first: u32,
    end: u32,
    ring: Vec<u16>,
}

#[derive(Serialize)]
struct Socket {
    state: &'static str,
    before_ms: u16,
    bias: &'static str,
    cycles: [[u16; 2]; 3],
}

#[derive(Serialize)]
struct Query {
    gate: [u16; 7],
    samples: [u16; 10],
}

#[derive(Serialize)]
struct Setting {
    gate: [u16; 7],
    period: u16,
    quiet: u8,
    spread: u8,
}

#[derive(Serialize)]
#[serde(untagged)]
enum Instrument {
    Check {
        low: u8,
        high: u8,
        action: &'static str,
    },
    Listen {
        pulls: [u8; 3],
        stride: u8,
        shift: i8,
        limit: bool,
    },
}

#[derive(Serialize)]
struct Turn<'a> {
    at_us: u32,
    duration_us: u32,
    kind: &'static str,
    detail: u16,
    instrument: Option<Instrument>,
    wire: &'a [u8],
}

fn gate(b: &[u8]) -> [u16; 7] {
    [
        b[0].into(),
        b[1].into(),
        b[2].into(),
        u16le(&b[4..]),
        u16le(&b[6..]),
        u16le(&b[8..]),
        b[3].into(),
    ]
}
fn setting(b: &[u8]) -> Setting {
    Setting {
        gate: gate(b),
        period: u16le(&b[10..]),
        quiet: b[12],
        spread: b[13],
    }
}

fn parse<'a>(data: &'a [u8], firmware: &'a str, build: &'a str) -> Result<Report<'a>> {
    let summary = Summary::parse(data).context("This version of Desktop can’t read the report.")?;
    let record = swir::parse(data)?;
    let h = record.header;
    let calibration = record
        .queries
        .iter()
        .map(|b| Query {
            gate: gate(b),
            samples: std::array::from_fn(|i| u16le(&b[10 + i * 2..])),
        })
        .collect();
    let turns = record
        .events
        .into_iter()
        .map(|event| Turn {
            at_us: u32le(event.meta),
            duration_us: u32le(&event.meta[4..]),
            kind: match event.kind {
                Kind::Sent => "sent",
                Kind::Received => "received",
                Kind::Idle => "idle",
                Kind::Invalid => "invalid",
                Kind::Failed => "failed",
            },
            detail: u16le(&event.meta[10..]),
            instrument: event.instrument.map(|[a, b]| match event.kind {
                Kind::Sent | Kind::Failed => Instrument::Check {
                    low: a & 15,
                    high: a >> 4,
                    action: ["centered", "retuned", "kept"][b as usize],
                },
                _ => Instrument::Listen {
                    pulls: [(a & 31) % 3, (a & 31) / 3 % 3, (a & 31) / 9],
                    stride: [5, 1, 2, 3][usize::from(a >> 5 & 3)],
                    shift: b as i8,
                    limit: a & 128 != 0,
                },
            }),
            wire: event.wire,
        })
        .collect();
    Ok(Report {
        format: 1,
        firmware,
        build,
        summary,
        outcome: summary.outcome(),
        millivolts: u16le(&h[34..]),
        heap_free: u32le(&h[36..]),
        stack_free: u32le(&h[40..]),
        socket: record.socket.map(|b| Socket {
            state: ["Empty", "Clamped", "Ready"][usize::from(b[12] - 1)],
            bias: ["held", "discharged", "active", "clamped"][usize::from(b[13])],
            before_ms: u16le(&b[14..]),
            cycles: std::array::from_fn(|pin| {
                std::array::from_fn(|edge| u16le(&b[pin * 4 + edge * 2..]))
            }),
        }),
        calibration,
        initial: setting(&h[48..]),
        turns,
        last: setting(&h[62..]),
        listen: u16le(&h[76..]),
        after: u16le(&h[78..]),
        first: u32le(&h[80..]),
        end: u32le(&h[84..]),
        ring: record
            .samples
            .iter()
            .copied()
            .map(u16::from_le_bytes)
            .collect(),
    })
}

/// Standalone HTML, including portable data for the offline firmware reader.
pub fn render(data: &[u8], firmware: &str, build: &str) -> Result<String> {
    let report = parse(data, firmware, build)?;
    let json = serde_json::to_string(&report)?.replace('<', "\\u003c");
    Ok(include_str!("report.html").replacen("<!--REPORT-->", &json, 1))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn report() -> [u8; 88] {
        let mut b = [0u8; 88];
        b[..5].copy_from_slice(b"SWIR\x01");
        b[7] = 5;
        b[8..16].copy_from_slice(&0x102030405060708u64.to_le_bytes());
        b[16..20].copy_from_slice(&88u32.to_le_bytes());
        b
    }

    #[test]
    fn read_socket_before_calibration() {
        let mut data = report().to_vec();
        assert!(parse(&data, "", "").unwrap().socket.is_none());
        data[5] |= 64;
        assert!(swir::parse(&data).is_err());
        data[16] += 16;
        data.extend(
            [15u16, 22, 49, 63, 19, 23, 3, 177]
                .map(u16::to_le_bytes)
                .concat(),
        );
        let socket = parse(&data, "", "").unwrap().socket.unwrap();
        assert_eq!(socket.state, "Ready");
        assert_eq!(socket.bias, "held");
        assert_eq!(socket.before_ms, 177);
        assert_eq!(socket.cycles, [[15, 22], [49, 63], [19, 23]]);
        data[100] = 4;
        assert!(swir::parse(&data).is_err());
    }

    #[test]
    fn one_attempt_even_if_a_new_game_starts_during_export() {
        let data = report();
        let s = Summary::parse(&data).unwrap();
        let download = |bytes: &[u8]| {
            s.download(|req| {
                assert_eq!(req[..8], data[8..16]);
                let start = u32le(&req[8..]) as usize;
                Ok(bytes[start..bytes.len().min(start + 9)].to_vec())
            })
        };
        assert_eq!(download(&data).unwrap(), data);
        assert!(download(&data[..77]).is_err());
        let mut changed = data;
        changed[8] += 1;
        assert!(
            download(&changed).is_err(),
            "Bind report pages to one attempt"
        );
    }

    #[test]
    fn tells_the_player_which_device_saved() {
        let mut data = report();
        for (flags, fault, message) in [
            (0, 8, "Couldn’t save the exchange"),
            (16, 0, "Check the other device"),
            (16, 8, "Save failed here, check partner"),
            (2, 0, "Saved on this Stick"),
            (2, 7, "Saved here, final reply failed"),
        ] {
            data[5..8].copy_from_slice(&[flags, 2, fault]);
            let summary = Summary::parse(&data).unwrap();
            assert_eq!(summary.outcome(), message);
        }
    }

    #[test]
    fn turn_extensions_stay_out_of_the_wire_bytes() {
        let mut frame = report().to_vec();
        frame[24] = 1;
        frame.extend([0, 0, 0, 0, 10, 0, 0, 0, 1, 1, 5, 0, 0x56]);
        frame[16] = 88 + 13;
        frame[44] = 13;
        let plain = parse(&frame, "", "").unwrap();
        assert_eq!(plain.turns[0].wire, [0x56]);
        assert!(plain.turns[0].instrument.is_none());
        frame[5] |= 32;
        assert!(
            parse(&frame, "", "").is_err(),
            "Require both check bytes on every turn"
        );
        frame.splice(100..100, [0x76, 1]);
        frame[16] += 2;
        frame[44] += 2;
        let current = parse(&frame, "", "").unwrap();
        assert_eq!(current.turns[0].wire, [0x56]);
        assert!(matches!(
            current.turns[0].instrument,
            Some(Instrument::Check {
                low: 6,
                high: 7,
                action: "retuned"
            })
        ));
        for value in [0x33ff, 0x0197, 0x0103, 0x0343u16] {
            frame[100..102].copy_from_slice(&value.to_le_bytes());
            assert!(
                parse(&frame, "", "").is_err(),
                "Use ordered 0–8 high counts and a known tuning result"
            );
        }
    }

    #[test]
    fn reads_setup_failures_and_rejects_bad_lengths() {
        let mut data = report();
        let html = render(&data, "v1</script>", "local").unwrap();
        assert!(html.contains("Couldn’t calibrate G5"));
        assert!(!html.contains("v1</script>"));
        for offset in [16, 26, 32, 44, 76, 84] {
            data[offset] += 1;
            assert!(
                render(&data, "", "").is_err(),
                "Check the length at {offset}"
            );
            data[offset] -= 1;
        }
        for end in 0..data.len() {
            assert!(render(&data[..end], "", "").is_err());
        }
    }
}
