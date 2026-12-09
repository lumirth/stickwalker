//! A retail Pokéwalker built from the unmodified upstream protocol file
//! (`pokewalker/upstream/src/support/ir.c`) and its EEPROM driver, run against
//! the Stick byte by byte on the walker's own clock. `c_shim/upstream_walker`
//! supplies the H8 around it: SCI3 in IrDA mode, Timer W, the M95512 on the SSU,
//! and a clock that counts the walker's executed blocks.

use std::sync::atomic::{AtomicBool, Ordering};

extern "C" {
    fn upstream_walker_open(
        image: *const u8,
        ppm: f64,
        random_state: u32,
        daily_steps: u32,
        hour_steps: u32,
        begin: u64,
        slow_eeprom: i32,
        states_per_block: f64,
    ) -> i32;
    fn upstream_walker_run(until: u64);
    fn upstream_walker_now() -> u64;
    fn upstream_walker_receive(at: u64, byte: u8) -> i32;
    fn upstream_walker_take(at: *mut u64, bytes: *mut u8, capacity: usize) -> usize;
    fn upstream_walker_result() -> i32;
    fn upstream_walker_overruns() -> u32;
    fn upstream_walker_eeprom(out: *mut u8);
}

/// IR_RESULT_* from upstream's `support/ir.h`, and the completion action that
/// ends a walker-to-walker exchange.
pub const IR_CMD_PEER_START: u8 = 0x16;

static OPEN: AtomicBool = AtomicBool::new(false);

pub struct UpstreamWalker {
    _private: (),
}

pub struct Options {
    pub ppm: f64,
    pub random_state: u32,
    pub daily_steps: u32,
    pub hour_steps: u32,
    /// Host cycle at which the walker's owner opens its connect screen.
    pub begin: u64,
    pub slow_eeprom: bool,
    /// Walker states charged per executed basic block (0: the shim's default).
    pub states_per_block: f64,
}

impl UpstreamWalker {
    /// One walker per process: the upstream code keeps its state in globals.
    pub fn open(eeprom: &[u8], options: &Options) -> Result<Self, String> {
        if eeprom.len() != 65536 {
            return Err("The upstream walker needs a 64 KiB EEPROM image".into());
        }
        if OPEN.swap(true, Ordering::SeqCst) {
            return Err("Only one upstream walker can run in a process".into());
        }
        let status = unsafe {
            upstream_walker_open(
                eeprom.as_ptr(),
                options.ppm,
                options.random_state,
                options.daily_steps,
                options.hour_steps,
                options.begin,
                i32::from(options.slow_eeprom),
                options.states_per_block,
            )
        };
        if status != 0 {
            return Err(format!("Upstream walker failed to start ({status})"));
        }
        Ok(Self { _private: () })
    }

    /// Run the walker until its clock reaches host cycle `until`.
    pub fn run(&mut self, until: u64) {
        unsafe { upstream_walker_run(until) }
    }

    pub fn now(&self) -> u64 {
        unsafe { upstream_walker_now() }
    }

    /// A byte whose stop bit the walker's SCI3 samples at host cycle `at`.
    pub fn receive(&mut self, at: u64, byte: u8) -> Result<(), String> {
        if unsafe { upstream_walker_receive(at, byte) } != 0 {
            return Err("Upstream walker receive queue overflowed".into());
        }
        Ok(())
    }

    /// The bytes the walker has started sending: (host cycle, byte).
    pub fn take(&mut self) -> Vec<(u64, u8)> {
        let mut at = [0u64; 256];
        let mut bytes = [0u8; 256];
        let mut out = Vec::new();
        loop {
            let n = unsafe { upstream_walker_take(at.as_mut_ptr(), bytes.as_mut_ptr(), at.len()) };
            out.extend(at[..n].iter().copied().zip(bytes[..n].iter().copied()));
            if n < at.len() {
                return out;
            }
        }
    }

    /// None while the session runs; then (IR_RESULT_*, completion action).
    pub fn result(&self) -> Option<(u8, u8)> {
        let r = unsafe { upstream_walker_result() };
        (r >= 0).then(|| (r as u8, (r >> 8) as u8))
    }

    pub fn overruns(&self) -> u32 {
        unsafe { upstream_walker_overruns() }
    }

    pub fn eeprom(&self) -> Vec<u8> {
        let mut out = vec![0u8; 65536];
        unsafe { upstream_walker_eeprom(out.as_mut_ptr()) };
        out
    }
}
