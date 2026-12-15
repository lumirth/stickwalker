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
        assert!(self.sent.len() > VISIT && peer.received.len() >= VISIT);
        assert_eq!(&self.tx[..self.sent[1]], &[0x56], "Start searching with FC");
        let at = self.sent.len() - VISIT;
        for i in 0..at {
            let early = &self.tx[self.sent[i]..self.sent[i + 1]];
            assert!(
                early == [0x56] || early.len() == 8 && early[..2] == [0x50, 0xa8],
                "Only discovery can be lost while the players turn"
            );
        }
        // F8 answers FA. In this direction the FC immediately before
        // F8 also reached the other walker and opened the conversation.
        let first = match &self.tx[self.sent[at]..][..2] {
            [0x50, 0xa8] => at,
            [0x52, 0xa8] => {
                assert_eq!(&self.tx[self.sent[at - 1]..self.sent[at]], &[0x56]);
                at - 1
            }
            _ => panic!("Begin the visit with FA/02 or F8/02"),
        };
        let delivered = self.sent.len() - first;
        assert!(peer.received.len() >= delivered);
        self.verify_delivery(peer, first, peer.received.len() - delivered);
    }

    pub fn verify_peer(&self, peer: &Self, lost: usize, probes: usize) {
        assert_eq!(self.probes, probes, "Use the first audible probe");
        assert!(lost <= probes, "Only opening probes may be lost");
        assert_eq!(&self.tx[..probes], vec![0x56; probes], "Open with FC");
        self.verify_delivery(peer, lost, 0);
    }

    fn verify_delivery(&self, peer: &Self, first_sent: usize, first_heard: usize) {
        assert_eq!(peer.invalid, 0);
        let sent = &self.sent[first_sent..];
        let heard = &peer.received[first_heard..];
        assert_eq!(sent.len(), heard.len(), "Account for each delivered train");
        assert!(
            self.tx[sent[0]..] == peer.rx[heard[0]..],
            "The other Stick read different bytes"
        );
        assert!(
            sent.iter()
                .zip(heard)
                .all(|(s, h)| s - sent[0] == h - heard[0]),
            "Keep each delivered train intact"
        );
    }
}

#[cfg(test)]
mod tests {
    use super::Traffic;

    // Only the first player misses a probe. The second answers on
    // its first listen. Content after the handshake is opaque here.
    fn responder() -> (Traffic, Traffic) {
        let mut sent = Traffic {
            tx: vec![0x56],
            sent: vec![0],
            probes: 1,
            ..Traffic::default()
        };
        for n in 0..26 {
            sent.sent.push(sent.tx.len());
            sent.tx.extend([0x50 + n, 0xa8, 0, 0, 0, 0, 0, 0]);
        }
        let heard = Traffic {
            rx: sent.tx[1..].to_vec(),
            received: sent.sent[1..].iter().map(|s| s - 1).collect(),
            ..Traffic::default()
        };
        (sent, heard)
    }

    #[test]
    fn answer_on_the_first_listen_while_turning() {
        let (sent, heard) = responder();
        sent.verify_approach(&heard);
    }

    #[test]
    #[should_panic(expected = "Keep each delivered train intact")]
    fn matching_bytes_can_still_have_a_misplaced_boundary() {
        let (sent, mut heard) = responder();
        heard.received[7] += 1;
        sent.verify_approach(&heard);
    }
}
