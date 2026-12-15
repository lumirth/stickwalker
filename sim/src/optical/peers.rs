//! Coordinate two complete boards without sharing the state of either game.
use super::world::{Span, World};
use std::{
    ops::Range,
    sync::{
        atomic::{AtomicU64, Ordering},
        mpsc, Arc,
    },
};

// The two machines share only incident light and a common time origin.
// A horizon t promises that all light starting before t is in the queue.
// The interval [t, t+dt) may still depend on a simultaneous launch at t.
pub struct OpticalPeer {
    mine: Arc<AtomicU64>,
    theirs: Arc<AtomicU64>,
    sent: u64,
    known: u64,
    outgoing: mpsc::Sender<Vec<Span>>,
    incoming: mpsc::Receiver<Vec<Span>>,
}

pub fn peers() -> [OpticalPeer; 2] {
    let a = Arc::new(AtomicU64::new(0));
    let b = Arc::new(AtomicU64::new(0));
    let (tx1, rx1) = mpsc::channel();
    let (tx2, rx2) = mpsc::channel();
    [
        OpticalPeer {
            mine: a.clone(),
            theirs: b.clone(),
            sent: 0,
            known: 0,
            outgoing: tx1,
            incoming: rx2,
        },
        OpticalPeer {
            mine: b,
            theirs: a,
            sent: 0,
            known: 0,
            outgoing: tx2,
            incoming: rx1,
        },
    ]
}

impl OpticalPeer {
    pub(super) fn progress(&mut self, tick: u64) {
        if tick - self.sent >= 512 {
            self.publish(tick);
        }
    }

    fn publish(&mut self, tick: u64) {
        if tick > self.sent {
            self.sent = tick;
            self.mine.store(tick, Ordering::Release);
        }
    }

    pub(super) fn synchronize(&mut self, world: &World, tick: u64) {
        if tick <= self.known {
            return;
        }
        self.publish(tick);
        let mut spins = 0;
        loop {
            self.known = self.theirs.load(Ordering::Acquire);
            if self.known >= tick {
                break;
            }
            spins += 1;
            if spins % 512 == 0 {
                std::thread::yield_now();
            } else {
                std::hint::spin_loop();
            }
        }
        while let Ok(light) = self.incoming.try_recv() {
            world.illuminate(&light);
        }
    }

    pub(super) fn radiate(&self, world: &World) {
        let _ = self.outgoing.send(world.emission());
    }
}
impl Drop for OpticalPeer {
    fn drop(&mut self) {
        self.publish(u64::MAX);
    }
}

// Both RMTs use the same timeline. Count only the uninterrupted run
// of overlapping transmissions before either player can listen.
pub fn opening_collisions(left: &[Range<u64>], right: &[Range<u64>]) -> usize {
    left.iter()
        .zip(right)
        .take_while(|(a, b)| a.start < b.end && b.start < a.end)
        .count()
}

#[test]
fn stop_at_the_first_nonoverlapping_probe() {
    let a = [10..20, 110..120, 210..220, 310..320];
    assert_eq!(opening_collisions(&a, &[0..10, 110..120]), 0);
    assert_eq!(opening_collisions(&a, &[10..20, 121..131]), 1);
    assert_eq!(
        opening_collisions(&a, &[10..20, 109..119, 220..230, 310..320]),
        2
    );
}
