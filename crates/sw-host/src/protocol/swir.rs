//! SWIR v1, shared between Desktop and the compiled firmware observer.
use anyhow::ensure;
use anyhow::{Context, Result};

pub const MAX_BYTES: usize = 88 + 16 + 192 * 30 + 65536 + 16384 * 2;
pub const SHORT: &str = "The Connect report is incomplete. Export it again from Diagnostics.";

pub fn u16le(b: &[u8]) -> u16 {
    u16::from_le_bytes([b[0], b[1]])
}
pub fn u32le(b: &[u8]) -> u32 {
    u32::from_le_bytes(b[..4].try_into().unwrap())
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Sent,
    Received,
    Idle,
    Invalid,
    Failed,
}

pub struct Event<'a> {
    pub meta: &'a [u8; 12],
    pub kind: Kind,
    pub instrument: Option<[u8; 2]>,
    pub wire: &'a [u8],
}

pub struct Record<'a> {
    pub header: &'a [u8; 88],
    pub socket: Option<&'a [u8; 16]>,
    pub queries: &'a [[u8; 30]],
    pub events: Vec<Event<'a>>,
    pub samples: &'a [[u8; 2]],
}

pub fn parse(data: &[u8]) -> Result<Record<'_>> {
    let (h, body) = data.split_first_chunk::<88>().context(SHORT)?;
    ensure!(
        &h[..5] == b"SWIR\x01" && data.len() == u32le(&h[16..]) as usize && data.len() <= MAX_BYTES,
        "{SHORT}"
    );
    let (socket, body) = if h[5] & 64 != 0 {
        let (value, rest) = body.split_first_chunk::<16>().context(SHORT)?;
        ensure!((1..=3).contains(&value[12]) && value[13] <= 3, "{SHORT}");
        (Some(value), rest)
    } else {
        (None, body)
    };
    let nq = u16le(&h[32..]) as usize;
    let bytes = u32le(&h[44..]) as usize;
    ensure!(nq <= 192 && bytes <= 65536, "{SHORT}");
    let (queries, rest) = body.split_at_checked(nq * 30).context(SHORT)?;
    let (mut turns, samples) = rest.split_at_checked(bytes).context(SHORT)?;
    ensure!(
        samples.len() == u32le(&h[84..]).min(16384) as usize * 2,
        "{SHORT}"
    );

    let mut events = Vec::new();
    let mut counts = [0u16; 4];
    let mut last_listen = 0;
    let mut last_activity = 0;
    while !turns.is_empty() {
        let (meta, rest) = turns.split_first_chunk::<12>().context(SHORT)?;
        let (instrument, rest) = if h[5] & 32 != 0 {
            let (pair, rest) = rest.split_first_chunk::<2>().context(SHORT)?;
            (Some(*pair), rest)
        } else {
            (None, rest)
        };
        let (wire, rest) = rest.split_at_checked(meta[9].into()).context(SHORT)?;
        let (kind, bucket) = match meta[8] {
            1 => (Kind::Sent, 0),
            2 => (Kind::Received, 1),
            3 => (Kind::Idle, 2),
            4 => (Kind::Invalid, 3),
            5 => (Kind::Failed, 0),
            _ => anyhow::bail!("{SHORT}"),
        };
        ensure!(
            wire.len() <= 144 && wire.is_empty() == (bucket >= 2),
            "{SHORT}"
        );
        if let Some([a, b]) = instrument {
            if bucket == 0 {
                ensure!(a & 15 <= a >> 4 && a >> 4 <= 8 && b <= 2, "{SHORT}");
            } else {
                ensure!(a & 31 < 27, "{SHORT}");
            }
        }
        counts[bucket] += 1;
        events.push(Event {
            meta,
            kind,
            instrument,
            wire,
        });
        if bucket != 0 {
            last_listen = events.len() as u16;
            if bucket != 2 {
                last_activity = last_listen;
            }
        }
        turns = rest;
    }
    if h[5] & 8 == 0 {
        let listen = u16le(&h[76..]);
        ensure!(
            counts == std::array::from_fn(|i| u16le(&h[24 + 2 * i..]))
                && (listen == last_listen || (listen > 0 && listen == last_activity)),
            "{SHORT}"
        );
    }
    Ok(Record {
        header: h,
        socket,
        queries: queries.as_chunks().0,
        events,
        samples: samples.as_chunks().0,
    })
}
