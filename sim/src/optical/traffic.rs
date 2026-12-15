//! Reconstruct each direction solely from the USB report a player can export.

#[derive(Default)]
pub struct Traffic {
    sent: Vec<usize>,
    received: Vec<usize>,
    tx: Vec<u8>,
    rx: Vec<u8>,
    invalid: usize,
    probes: usize,
}

impl Traffic {
    pub(super) fn first_attempt(&self) -> (&[u8], &[u8]) {
        assert_eq!(self.probes, 1, "Connect on the first probe");
        assert_eq!(self.invalid, 0, "Receive every burst cleanly");
        (&self.tx, &self.rx)
    }

    // Only read the player's USB export, after the exchange has ended.
    pub fn from_report(record: crate::swir::Record<'_>) -> Self {
        use crate::swir::{u32le, Kind};
        let mut bytes = Self::default();
        let mut end = 0;
        for e in record.events {
            let start = u32le(e.meta);
            assert!(start >= end, "Overlapping events in a half-duplex link");
            end = start + u32le(&e.meta[4..]);
            match e.kind {
                Kind::Sent => {
                    bytes.probes += usize::from(e.wire.len() == 1);
                    bytes.sent.push(bytes.tx.len());
                    bytes.tx.extend(e.wire);
                }
                Kind::Received => {
                    bytes.received.push(bytes.rx.len());
                    bytes.rx.extend(e.wire);
                }
                Kind::Idle => (),
                Kind::Invalid | Kind::Failed => bytes.invalid += 1,
            }
        }
        assert!(end <= u32le(&record.header[20..]));
        bytes
    }

    pub fn verify_close(&self) {
        assert_eq!(self.invalid, 0);
        let at = self.rx.len() - 8;
        assert_eq!(
            &self.rx[at..at + 2],
            &[0xf4 ^ 0xaa, 1 ^ 0xaa],
            "Block only the Game Card's commit. Deliver the following close."
        );
    }

    pub fn verify_silence(&self, probes: u32) {
        assert_eq!(self.tx, vec![0x56; probes as usize]);
        assert!(
            self.rx.is_empty() && self.invalid == 0,
            "Keep listening through electrical activity without publishing a burst"
        );
    }

    pub fn verify_approach(&self, peer: &Self) {
        // An FC can be heard while the narrower return path still
        // misses. Allow unanswered FC/FA before the successful handshake.
        // Each walker then sends 26 trains through the last PEER_START.
        const VISIT: usize = 26;
        assert!(self.probes > 1 && self.sent.len() > VISIT && peer.received.len() >= VISIT);
        let at = self.sent.len() - VISIT;
        for i in 0..at {
            let early = &self.tx[self.sent[i]..self.sent[i + 1]];
            assert!(
                early == [0x56] || early.len() == 8 && early[..2] == [0x50, 0xa8],
                "Only discovery can be lost while the players turn"
            );
        }
        let sent = &self.tx[self.sent[at]..];
        let heard = &peer.rx[peer.received[peer.received.len() - VISIT]..];
        assert_eq!(peer.invalid, 0);
        assert!(
            sent == heard,
            "Check the final handshake and every subsequent wire byte"
        );
    }

    pub fn verify_peer(&self, peer: &Self, lost: usize, probes: usize) {
        assert_eq!(self.probes, probes, "Use the first audible probe");
        assert!(lost <= probes, "Only opening probes may be lost");
        assert_eq!(self.invalid, 0);
        assert_eq!(&self.tx[..probes], vec![0x56; probes], "Open with FC");
        let sent = &self.tx[lost..];
        assert_eq!(sent.len(), peer.rx.len(), "Account for each delivered byte");
        assert!(sent == peer.rx, "The other Stick read different bytes");
        assert!(
            self.sent[lost..]
                .iter()
                .map(|start| start - lost)
                .eq(peer.received.iter().copied()),
            "Keep each delivered train intact"
        );
    }
}
