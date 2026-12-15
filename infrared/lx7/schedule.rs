//! Exercise the assembly and native schedules on identical digital inputs.
//! Neither gets timing information from the other. Test the inputs to
//! the photodiode calculation independently of any optical scene.
use super::{bus_edge, k150, Ctx, Observer, Soc, SocBus, Stop, Wants, S3};
use emu_core::Bus;
use esp_soc::SocBus as _;
use std::{cell::RefCell, rc::Rc};

const PROGRAM: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/schedule.bin"));
const IRAM: u32 = 0x40380000;
const SETTINGS: u32 = 0x3fca0000;
const RING: u32 = SETTINGS + 256;
const GPIO: u32 = 0x60004000;
const MUX: u32 = 0x60009018;

unsafe extern "C" {
    fn g5_schedule(
        gate: *const u32,
        issue: u32,
        mmio: u32,
        phase: u32,
        input: *const u8,
        events: *mut u32,
        capacity: u32,
        words: *mut u16,
        wait: u32,
        status: *mut u32,
    ) -> u32;
}

struct Input {
    bits: Rc<Vec<u8>>,
    position: usize,
    phase: u64,
    pins: Rc<RefCell<Vec<u32>>>,
    load: u32,
}

impl Observer<S3> for Input {
    fn name(&self) -> &'static str {
        "G5 sampler comparison"
    }
    fn wants(&self) -> Wants {
        Wants::INSN
    }
    fn on_insn(
        &mut self,
        cx: &Ctx,
        core: usize,
        _: &<S3 as Soc>::Core,
        bus: &mut SocBus,
        pc: u32,
    ) -> Option<Stop> {
        assert_eq!(core, 0);
        if pc == IRAM {
            return Some(Stop::MaxInsns);
        }
        let opcode = &PROGRAM[(pc - IRAM) as usize..];
        let pin =
            ((bus.periph.gpio.enable as u32 & 32) >> 3) | (bus.periph.io_mux.read(24) >> 7 & 3);
        if pin != self.load {
            self.load = pin;
            self.pins
                .borrow_mut()
                .push(16 * bus_edge(cx.cycles, self.phase) as u32 + pin);
        }
        if opcode[0] & 15 == 4 && opcode[1..3] == [8, 0x65] {
            // EE.GET_GPIO_IN
            let high = (self.bits[self.position / 8] >> (self.position % 8)) & 1;
            self.position += 1;
            self.pins.borrow_mut().push(16 * cx.cycles as u32 + 8 + pin);
            bus.gpio_set_input(5, high != 0);
        }
        None
    }
}

#[derive(PartialEq, Debug)]
enum Run {
    Calibration,
    Timeout,
    Reply,
    Full,
}

fn compare(index: usize, gate: [u32; 7], issue: u32, mmio: u32, phase: u32, run: Run) {
    let calibration = run == Run::Calibration;
    let wait = if calibration { 0 } else { 100 };
    let (mut m, _board) = k150::machine(Default::default());
    esp32s3::service::attach(&mut m, crate::service_profile(issue, mmio)).unwrap();
    // IDF 5.5.1 S3 system_reg.h and gpio_reg.h, matrix signal 221.
    for (reg, value) in [
        (0x600c0010, 6),
        (0x600c0060, 1 << 10),
        (GPIO + 0x568, 0x500),
        (GPIO + 0x154 + 4 * 221, 0x85),
        (GPIO + 0x154 + 4 * 222, 0xbc),
        (GPIO + 0x154 + 4 * 223, 0xbc),
        (GPIO + 0x154 + 4 * 224, 0xbc),
        (GPIO + 0x154 + 4 * 225, 0xb8), // unrelated high channel
        (GPIO + 0x154 + 4 * 226, 0xc5), // and inverted G5
        (MUX, 0x1200),
    ] {
        m.bus.write32(reg, value).unwrap();
    }
    let [a, b, c, first, middle, last, _] = gate;
    let direction = if a == 1 && c == 2 { u32::MAX } else { 1 };
    let bias = |n: u32| 0x1200u32 | (n << 7);
    let rotation = if issue == 1 { 0xaaaaaaab } else { 0x55555556 };
    // Cross a CCOUNT wrap during the run, with a common origin.
    let epoch = u32::MAX - 32767;
    let settings = [
        GPIO,
        MUX,
        bias(a),
        bias(b),
        bias(c),
        first,
        middle,
        last,
        if calibration { u32::MAX } else { 240 * wait },
        96000,
        if calibration { 8 } else { 1 },
        RING,
        0,
        i32::MAX as u32,
        16384 - 512,
        if calibration { 10 } else { u32::MAX },
        if calibration { last } else { 1 },
        if calibration { last } else { last + 4 },
        0xcccc,
        direction,
        epoch,
        rotation,
        (-65536i32) as u32,
    ];
    for (j, &v) in settings.iter().enumerate() {
        m.bus.write32(SETTINGS + 4 * j as u32, v).unwrap();
    }
    m.bus.load_bytes(IRAM, PROGRAM).unwrap();
    m.cores[0].ccount = epoch;
    m.cores[0].pc =
        IRAM + u32::from_le_bytes(PROGRAM[4 * index..4 * index + 4].try_into().unwrap());
    m.cores[0].ps = 0x6000f; // CALL8 window, interrupts masked
    m.cores[0].set_ar(1, SETTINGS + 60000);
    m.cores[0].set_ar(8, (IRAM & 0x3fff_ffff) | 0x8000_0000);
    m.cores[0].set_ar(10, SETTINGS);

    // Two runs of corrections, a clean trigger, then 400 µs of quiet.
    // The alternating bits would catch a stale pin or a repeated read.
    let mut data = vec![0xd5; 16384];
    if run == Run::Full {
        for word in data[7..].iter_mut().step_by(7) {
            *word = 0;
        }
    } else if run == Run::Timeout {
        // One excursion can span three banks. It must not arm the deadline.
        data[7..10].fill(0);
    } else {
        data[..20].copy_from_slice(&[
            0x33, 0xff, 0x11, 0xff, 0x7f, 0x15, 0x03, 0x81, 0x22, 0x07, 0x0e, 0xf1, 0xd5, 0xd5,
            0xd5, 0x00, 0x02, 0x1f, 0xe3, 0xd5,
        ]);
        data[24] = 0; // a second flash after the split at 15..16
    }
    let bits = Rc::new(data);
    let pins = Rc::new(RefCell::new(Vec::new()));
    m.add_observer(Box::new(Input {
        bits: bits.clone(),
        position: 0,
        phase: phase.into(),
        pins: pins.clone(),
        load: 0,
    }));
    let stop = m.run(5_000_000);
    let count = m.cores[0].get_ar(10) as usize;
    assert!(
        m.cores[0].pc == IRAM && (10..16384).contains(&count),
        "Check sampler exit {stop:?} at {:x}, count {count}",
        m.cores[0].pc
    );
    match run {
        Run::Calibration => assert_eq!(count, 10),
        Run::Full => assert_eq!(count, 17 + (16384 - 512) + 1),
        Run::Reply => assert!(count > 200, "Wait for the gap after a trigger"),
        Run::Timeout => assert!(count < 200, "Stop on the original deadline in silence"),
    }
    let mut words = vec![0; 16384];
    let mut expected = vec![0; 14 * 16384];
    let mut status = [0; 3];
    let n = unsafe {
        g5_schedule(
            gate.as_ptr(),
            issue,
            mmio,
            phase,
            bits.as_ptr(),
            expected.as_mut_ptr(),
            expected.len() as u32,
            words.as_mut_ptr(),
            wait,
            status.as_mut_ptr(),
        )
    } as usize;
    let [trigger, banks, elapsed] = status;
    let pins = pins.borrow();
    for (i, (&live, &fast)) in pins.iter().zip(&expected[..n]).enumerate() {
        assert_eq!(
            (live / 16, live % 16),
            (fast / 16, fast % 16),
            "Check measure.S against sampler.c at {i}, {gate:?}, {issue}/{mmio}, phase {phase}"
        );
    }
    assert_eq!(
        pins.len(),
        n,
        "Check the last release and the listen deadline"
    );
    assert_eq!(
        m.bus.read32(SETTINGS + 52).unwrap(),
        trigger,
        "Check the trigger index"
    );
    assert_eq!(count as u32, banks, "Check bank count");
    assert_eq!(
        m.cores[0].ccount.wrapping_sub(epoch),
        elapsed,
        "Check exit cost for {issue} cycles/issue with wait {wait}"
    );
    for (i, &word) in words.iter().take(count).enumerate() {
        let live = m.bus.read16(RING + 2 * i as u32).unwrap();
        assert_eq!(live, word, "Check GPIO reduction and CCOUNT at bank {i}");
    }
}

#[test]
fn native_schedule_matches_the_lx7() {
    let gates = [
        [1, 0, 2, 28, 13, 19, 1],
        [1, 0, 1, 9, 17, 6, 2],
        [2, 2, 0, 9, 2, 24, 3],
        [1, 0, 0, 5, 15, 29, 5],
        [0, 0, 0, 0, 0, 40, 1],
    ];
    compare(0, gates[0], 2, 9, 2, Run::Full);
    for (i, gate) in gates.into_iter().enumerate() {
        for issue in [1, 2] {
            for mmio in [6, 9, 12] {
                for phase in 0..3 {
                    // Calibration, silence, and a reply followed by a gap.
                    for run in [Run::Calibration, Run::Timeout, Run::Reply] {
                        compare(i, gate, issue, mmio, phase, run);
                    }
                }
            }
        }
    }
}
