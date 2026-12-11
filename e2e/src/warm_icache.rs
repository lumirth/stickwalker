//! The emulator prices every instruction fetch as an I-cache hit ("Instruction cache is assumed
//! warm", esp32sim memory_cost_model.rs). This runs the blocks the cores execute through the
//! S3's I-cache to measure what that leaves unpriced. The S3 documents the geometry (16 KB,
//! 8-way, 32 B lines, shared by both cores; Auto-Preload off in ESP-IDF) but not the
//! replacement policy, so it runs LRU and round-robin side by side.

use std::cell::{Cell, RefCell};
use std::collections::{HashMap, HashSet};
use std::rc::Rc;

use esp32s3::approximate_cache::CacheConfig;

const FLASH_CODE: std::ops::Range<u32> = 0x4200_0000..0x4400_0000;

/// One I-cache under both candidate replacement policies.
pub struct ICacheSim {
    sets: usize,
    ways: usize,
    lru: Vec<Vec<u32>>,
    round_robin: Vec<(Vec<u32>, usize)>,
    pub misses_lru: u64,
    pub misses_round_robin: u64,
    pub distinct_lines: HashSet<u32>,
}

impl ICacheSim {
    pub fn new(cache: &CacheConfig) -> Self {
        let sets = cache.capacity_bytes / cache.line_bytes as usize / cache.ways;
        ICacheSim {
            sets,
            ways: cache.ways,
            lru: vec![Vec::new(); sets],
            round_robin: vec![(Vec::new(), 0); sets],
            misses_lru: 0,
            misses_round_robin: 0,
            distinct_lines: HashSet::new(),
        }
    }

    pub fn touch(&mut self, line: u32) {
        self.distinct_lines.insert(line);
        let set = line as usize % self.sets;
        let lru = &mut self.lru[set];
        if let Some(i) = lru.iter().position(|&l| l == line) {
            lru.remove(i);
        } else {
            self.misses_lru += 1;
            if lru.len() == self.ways { lru.remove(0); }
        }
        lru.push(line);
        let (ways, next) = &mut self.round_robin[set];
        if !ways.contains(&line) {
            self.misses_round_robin += 1;
            if ways.len() < self.ways { ways.push(line); } else { ways[*next] = line; *next = (*next + 1) % self.ways; }
        }
    }
}

/// Feeds the I-cache with every flash block either core runs while `armed`.
pub struct FlashFetches {
    pub armed: Rc<Cell<bool>>,
    pub sim: Rc<RefCell<ICacheSim>>,
    pub cpu1_flash_pc: Rc<Cell<Option<u32>>>,
    line_bytes: u32,
    /// The firmware's flash code from FLASH_CODE.start, to find where each block ends.
    code: Vec<u8>,
    spans: HashMap<(u32, u32), (u32, u32)>,
}

impl FlashFetches {
    pub fn new(cache: &CacheConfig, code: Vec<u8>) -> Self {
        FlashFetches { armed: Rc::default(), sim: Rc::new(RefCell::new(ICacheSim::new(cache))), cpu1_flash_pc: Rc::default(), line_bytes: cache.line_bytes, code, spans: HashMap::new() }
    }
}

/// The I-cache lines a block of `insns` instructions from `pc` covers.
pub fn block_lines(code: &[u8], base: u32, pc: u32, insns: u32, line_bytes: u32) -> (u32, u32) {
    let mut end = pc;
    for _ in 0..insns {
        let at = (end - base) as usize;
        let mut bytes = [0u8; 4];
        for (k, b) in bytes.iter_mut().enumerate() { *b = code.get(at + k).copied().unwrap_or(0); }
        end += u32::from(xtensa_lx7::decode::decode(end, bytes).len).max(2);
    }
    (pc / line_bytes, (end - 1) / line_bytes)
}

impl esp_soc::Observer<esp32s3::S3> for FlashFetches {
    fn name(&self) -> &'static str { "flash-fetches" }
    fn wants(&self) -> esp_soc::Wants { esp_soc::Wants::BLOCK }
    fn on_block(&mut self, _cx: &esp_soc::Ctx, core: usize, pc: u32, insns: u32) {
        if !self.armed.get() || !FLASH_CODE.contains(&pc) { return; }
        if core == 1 && self.cpu1_flash_pc.get().is_none() { self.cpu1_flash_pc.set(Some(pc)); }
        let (code, line_bytes) = (&self.code, self.line_bytes);
        let &mut (first, last) = self.spans.entry((pc, insns)).or_insert_with(|| block_lines(code, FLASH_CODE.start, pc, insns, line_bytes));
        let mut sim = self.sim.borrow_mut();
        for line in first..=last { sim.touch(line); }
    }
    fn report(&mut self, _cx: &esp_soc::Ctx) -> String { String::new() }
}

/// CPU0 cycles the warm-I-cache price leaves out, under the worse of the two policies: each
/// miss stalls for a whole line fill, which straight-line code waits out even with early
/// restart (the line arrives at 24 cycles a word).
pub fn unpriced_cycles(sim: &ICacheSim, cache: &CacheConfig) -> u64 {
    sim.misses_lru.max(sim.misses_round_robin) * u64::from(cache.fill_cycles)
}

/// The most readings those cycles could have added to the ring: CPU0 consumes one reading per
/// `cycles_per_reading`, so a stall of that many cycles leaves one more behind.
pub fn unpriced_backlog(sim: &ICacheSim, cache: &CacheConfig, cycles_per_reading: f64) -> f64 {
    unpriced_cycles(sim, cache) as f64 / cycles_per_reading
}

/// The sampler on CPU1 runs from IRAM; flash fetches there share CPU0's I-cache and flash bus
/// and delay its pin writes, none of which the emulator prices.
pub fn cpu1_in_flash(cpu1_flash_pc: Option<u32>) -> Option<String> {
    cpu1_flash_pc.map(|pc| format!("CPU1 ran flash code at {pc:#010x} while receiving; the sampler must stay in IRAM, or its fetches share CPU0's I-cache and flash bus unpriced"))
}

#[cfg(test)]
mod tests {
    use super::*;
    const S3: CacheConfig = CacheConfig { capacity_bytes: 16384, line_bytes: 32, ways: 8, hit_cycles: 0, fill_cycles: 252, writeback_cycles: 96 };
    const SETS: u32 = 64;

    fn run(sim: &mut ICacheSim, set: u32, lines: u32, passes: u32) {
        for _ in 0..passes { for k in 0..lines { sim.touch(set + k * SETS); } }
    }

    #[test]
    fn a_loop_that_fits_its_set_misses_only_once_per_line() {
        let mut sim = ICacheSim::new(&S3);
        run(&mut sim, 5, 8, 100);
        assert_eq!((sim.misses_lru, sim.misses_round_robin), (8, 8));
    }

    #[test]
    fn a_loop_one_line_over_its_set_misses_every_time_under_lru() {
        let mut sim = ICacheSim::new(&S3);
        run(&mut sim, 5, 9, 100);
        assert_eq!(sim.misses_lru, 900);
        assert!(sim.misses_round_robin > 9 && sim.misses_round_robin <= 900, "{}", sim.misses_round_robin);
    }

    #[test]
    fn each_miss_costs_a_line_fill_of_backlog_time() {
        let mut sim = ICacheSim::new(&S3);
        run(&mut sim, 5, 9, 100);
        assert_eq!(unpriced_cycles(&sim, &S3), 900 * 252);
        assert_eq!(unpriced_backlog(&sim, &S3, 252.0), 900.0);
    }

    #[test]
    fn cpu1_running_flash_code_is_refused() {
        assert!(cpu1_in_flash(None).is_none());
        let why = cpu1_in_flash(Some(0x4201_0000)).expect("CPU1 in flash");
        assert!(why.contains("CPU1") && why.contains("IRAM"), "{why}");
    }

    #[test]
    fn a_block_covers_the_lines_its_instructions_reach() {
        // Three 3-byte NOPs (f0 20 00) from 30 bytes into a line end in the next line.
        let code = [0xf0, 0x20, 0x00].repeat(20);
        assert_eq!(block_lines(&code, 0x4200_0000, 0x4200_0000 + 30, 3, 32), (0x4200_0000 / 32, 0x4200_0000 / 32 + 1));
    }
}
