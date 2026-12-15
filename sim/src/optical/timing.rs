//! Observe execution costs independently of the game's own clock.
use esp32s3::{bus::SocBus, S3};
use esp_soc::Soc;

// A second clock for the deployed sampler. Count one steady trip
// around measure.S. A single float saves three register accesses,
// two loop setups and ten issue slots. Both schedules take seven
// spacings for eight reads and one to three NOPs for alignment.
// Compare with what the actual guest reported, after the exchange.
fn bank_cycles(profile: esp32s3::service::Profile, query: &[u8; 30]) -> u32 {
    use crate::swir::u16le;
    let delay: u32 = [4, 6, 8]
        .map(|j| u32::from(u16le(&query[j..])))
        .iter()
        .sum();
    let floating = u16le(&query[4..]) == 0;
    let (bus, loops, fixed) = if floating {
        assert_eq!(&query[..4], &[0, 0, 0, 1]);
        assert_eq!(u16le(&query[6..]), 0);
        (3, 2, 73)
    } else {
        (6, 4, 83)
    };
    let service = bus * profile.memory.mmio.cycles(4) as u32 + loops * 5 + profile.taken_branch;
    let slots = fixed + 7 * u32::from(query[3]) + delay;
    (1..=3)
        .map(|pad| service + (slots + pad) * profile.issue)
        .find(|period| period % 3 == 0)
        .expect("Run the service comparison at one or two cycles per issue")
}

pub fn check_cadence(record: &crate::swir::Record<'_>, profile: esp32s3::service::Profile) {
    use crate::swir::u16le;
    for (i, query) in record.queries.iter().enumerate() {
        let period = bank_cycles(profile, query) & 4095;
        // Use the same eight interior intervals as the calibration.
        for j in (14..30).step_by(2) {
            let dt = u16le(&query[j..]).wrapping_sub(u16le(&query[j - 2..])) & 4095;
            assert_eq!(
                u32::from(dt),
                period,
                "Query {i}, bank {}. Check SRAM dependencies, instruction counts and APB \
                 alignment in measure.S and qualify/sampler.c",
                (j - 10) / 2
            );
        }
    }
}

#[test]
fn allow_a_nonzero_alignment_loop() {
    let mut query = [0u8; 30];
    query[3] = 2;
    query[4] = 1;
    query[6] = 1;
    query[8] = 10;
    // Before the loop the periods are 186 and 295. The first case
    // needs three alignment instructions, the second just one.
    assert_eq!(bank_cycles(crate::service_profile(1, 9), &query), 189);
    assert_eq!(bank_cycles(crate::service_profile(2, 9), &query), 297);

    let mut float = [0u8; 30];
    float[3] = 1;
    float[8] = 40;
    assert_eq!(bank_cycles(crate::service_profile(2, 9), &float), 282);
}

// Optional observer. The application supplies no timestamps or markers.
// At a windowed CALL8 entry the return PC is still in the caller's a8.
// Handle the long CALLX8 form the same way, including time in callees,
// stalled flash commands, ISRs and scheduling within the measured call.
#[derive(Default)]
pub(super) struct Timer {
    name: String,
    entry: u32,
    back: Option<(u32, u32)>,
    start: u64,
    total: u64,
    peak: u64,
    calls: u64,
    window: u32,
    banks: u64,
    active: u64,
    costliest: u64,
}

impl Timer {
    pub(super) fn selected() -> Vec<Self> {
        std::env::var("STICK_SIM_TIME")
            .unwrap_or_default()
            .split(',')
            .filter(|s| !s.is_empty())
            .map(|pair| {
                let (name, address) = pair.split_once('=').unwrap();
                Self {
                    name: name.into(),
                    entry: address.parse().unwrap(),
                    ..Default::default()
                }
            })
            .collect()
    }
    pub(super) fn visit(&mut self, pc: u32, cpu: &<S3 as Soc>::Core, tick: u64) {
        if self
            .back
            .is_some_and(|(addr, sp)| addr == pc && sp == cpu.get_ar(1))
        {
            let elapsed = tick - self.start;
            self.calls += 1;
            if self.window != 0 {
                let banks = u64::from(self.window);
                self.banks += banks;
                self.active += elapsed;
                self.costliest = self.costliest.max(elapsed.div_ceil(banks));
            }
            self.total += elapsed;
            self.peak = self.peak.max(elapsed);
            self.back = None;
        }
        if pc == self.entry {
            let link = cpu.get_ar(8);
            assert_eq!(link >> 30, 2, "Choose a CALL8 or CALLX8 callee");
            let caller = ((link & 0x3fff_ffff) | (pc & 0xc000_0000), cpu.get_ar(1));
            // on_insn sees the PC before interrupt delivery. Returning to
            // the same ENTRY with the same caller resumes its original bill.
            if let Some(active) = self.back {
                assert_eq!(active, caller, "Time only nonrecursive functions");
                return;
            }
            self.back = Some(caller);
            self.start = tick;
            if self.name == "ir_decode" {
                // Arguments three and four in the caller window are the
                // trigger and end indices. Include the same pre-roll as
                // the fast model. Exclude empty listens and overruns.
                let (first, end) = (cpu.get_ar(12), cpu.get_ar(13));
                self.window = if first < end && end - first < 16384 - 512 {
                    end - first + first.min(512)
                } else {
                    0
                };
            }
        }
    }

    pub(super) fn report(&self) {
        if self.banks != 0 {
            eprintln!(
                "{} retained banks, {} ticks/bank, {} peak mean for one reply",
                self.banks,
                self.active.div_ceil(self.banks),
                self.costliest
            );
        }
        eprintln!(
            "{} · {} completed calls, {} µs total, {} µs peak{}",
            self.name,
            self.calls,
            self.total / 240,
            self.peak / 240,
            if self.back.is_some() {
                ", last call still active"
            } else {
                ""
            }
        );
    }
}

#[test]
fn interrupt_before_entry_counts_once_and_costs_time() {
    let mut cpu = <S3 as Soc>::Core::default();
    cpu.set_ar(8, 0x8200_0300);
    cpu.set_ar(1, 0x3fca_1000);
    let mut timer = Timer {
        entry: 0x4200_1000,
        ..Timer::default()
    };
    timer.visit(timer.entry, &cpu, 100);
    timer.visit(0x4037_0000, &cpu, 101);
    timer.visit(timer.entry, &cpu, 140);
    timer.visit(0x4200_0300, &cpu, 210);
    assert_eq!((timer.calls, timer.total), (1, 110));
    assert!(timer.back.is_none());
}

// Observe the same interval as the optical attachment. Boot and prior
// menu work should not count toward the cost of a conversation.
pub(super) fn account(bus: &SocBus, initial: Option<esp32s3::service::Observations>) {
    let Some(a) = initial else {
        return;
    };
    let b = bus.observations().unwrap();
    assert_eq!(b.unsupported, None, "Resolve the missing device service");
    assert_eq!(b.lost, a.lost, "Check DMA FIFO service and overflow");
    let [data, code] = [0, 1].map(|i| b.fills[i] - a.fills[i]);
    eprintln!(
        "Observed {code} instruction and {data} data fills, {} SPI3 wire bytes, {} CPU and {} DMA wait ticks.",
        b.shifted - a.shifted, b.cpu_wait_ticks[0] - a.cpu_wait_ticks[0], b.dma_wait_ticks - a.dma_wait_ticks
    );
}
