pub mod board;
pub mod clock;
pub mod energy;
pub mod freshness;
pub mod gameplay;
pub mod heldout;
pub mod knobs;
pub mod management;
pub mod optics;
pub mod pad_physics;
pub mod peer;
pub mod recovery;
pub mod rig;
pub mod speaker;
pub mod upstream_walker;
pub mod walkers;
pub mod warm_icache;

pub use board::{Motion, Panel, Pm};
pub use rig::Rig;

pub const CYCLES_PER_MS: u64 = 240_000;
pub const SAVE: usize = 0x610000;
pub const PM_IRQ: u8 = 13;
