mod cases;
#[path = "../../crates/sw-host/src/save/journal.rs"]
mod journal;
mod language;
mod optical;
mod save;
#[path = "../../crates/sw-host/src/protocol/swir.rs"]
mod swir;
use save::WALKER;
#[path = "../../crates/sw-host/src/protocol/wire.rs"]
mod wire;
use esp32s3::board::k150::{self, FRONT, SIDE};
use esp32s3::timeline::Timeline;
use esp32s3::Machine;
use std::{env, fs};
const MS: u64 = esp32s3::periph::CPU_HZ / 1000;

fn output(name: &str) -> std::path::PathBuf {
    std::path::PathBuf::from(env::var_os("STICK_SIM_OUT").unwrap_or_else(|| "../build/sim".into()))
        .join(name)
}

fn empty_flash() -> Vec<u8> {
    // Every boot in a campaign uses the same program, even while a
    // developer builds a new one for the next experiment.
    static FIRMWARE: std::sync::OnceLock<Vec<u8>> = std::sync::OnceLock::new();
    FIRMWARE
        .get_or_init(|| {
            fs::read(env::var_os("STICK_SIM_IMAGE").expect("Run sim/run to prepare the flash"))
                .expect("Read the firmware chosen by sim/run")
        })
        .clone()
}

fn paired_flash() -> Vec<u8> {
    let mut image = empty_flash();
    image[WALKER..WALKER + wire::SAVE_SIZE].copy_from_slice(&save::paired(12345));
    image
}

// Flash clocks are thirds of the simulation timebase. The bootloader
// switches to quad I/O. Price a fresh EB read on every flash line fill.
// ESP-IDF's S3 rom/spi_flash.h expresses the address and dummy lengths
// as count−1. A 32-byte line costs 84 clocks in all.
fn service_profile(cpi: u32, mmio_ticks: u32) -> esp32s3::service::Profile {
    let mut p = esp32s3::service::Profile::payload_only();
    p.issue = cpi;
    p.sram_load_use = true;
    p.memory.mmio.latency = mmio_ticks;
    p.memory.flash.latency = (8 + 24 / 4 + 6) * 3;
    p
}

#[test]
fn execution_costs() {
    let profile = service_profile(1, 9);
    assert_eq!(profile.memory.flash.cycles(32), 252);
    assert_eq!(profile.memory.flash.cycles(16), 156);
    assert_eq!(profile.memory.mmio.cycles(4), 9);
    assert_eq!(profile.memory.internal.cycles(4), 0);
    assert!(profile.sram_load_use);
    assert_eq!(profile.dma_sram.cycles(4), 3);
}

struct Device {
    machine: Machine,
    board: k150::Shared,
    socket: optical::Socket,
    time: Timeline,
    service: Option<esp32s3::service::Profile>,
    seq: u16,
    serial: u8,
}
impl Device {
    fn paired() -> Self {
        Self::boot(&paired_flash(), true)
    }

    fn boot(image: &[u8], usb: bool) -> Self {
        Self::boot_monitor(image, usb, false)
    }

    fn boot_monitor(image: &[u8], usb: bool, watch_flash: bool) -> Self {
        Self::assembly(image, usb, watch_flash, 1, k150::Unit::default())
    }

    fn cold_start(&self) -> Self {
        Self::assembly(
            &self.machine.bus.flash,
            true,
            false,
            self.serial,
            self.board.borrow().unit(),
        )
    }

    fn assembly(
        image: &[u8],
        usb: bool,
        watch_flash: bool,
        serial: u8,
        mut unit: k150::Unit,
    ) -> Self {
        if env::var("STICK_SIM_FLASH").as_deref() == Ok("slow") {
            unit.flash = esp32s3::bus::FlashTiming::SLOW;
        }
        let cap = env::var("STICK_SIM_CAP").unwrap().parse().unwrap();
        let cpi = env::var("STICK_SIM_CPI").unwrap().parse().unwrap();
        let (mut machine, board) = k150::machine_with_unit(
            k150::Inputs {
                mac: [2, 5, 0, 0, 0, serial],
                vbus: usb,
                serial_host: usb,
                ..Default::default()
            },
            unit,
        )
        .unwrap();
        machine
            .load_rom(&fs::read(env::var("STICK_SIM_ROM").unwrap()).unwrap())
            .unwrap();
        machine.console.capture = true;
        machine.console.mask = 3;
        machine.dbg.stop_on_unimplemented = true;
        machine.write_flash(0, image).unwrap();
        let service = env::var_os("STICK_SIM_SERVICE").map(|_| {
            let price = env::var("STICK_SIM_MMIO")
                .map(|s| s.parse().expect("MMIO time in reference ticks"))
                .unwrap_or(9);
            service_profile(cpi, price)
        });
        let mut time = if let Some(profile) = service {
            esp32s3::service::attach(&mut machine, profile).unwrap();
            Timeline::default()
        } else {
            Timeline::batched(&mut machine, cpi, cap).unwrap()
        };
        time.single_tick = cap == 1;
        if watch_flash {
            machine.bus.flash_log = Some(Vec::new());
        }
        machine.boot_rom();
        let mut device = Self {
            socket: optical::socket(&mut machine, unit),
            machine,
            board,
            time,
            service,
            seq: 0,
            serial,
        };
        if usb {
            device.enumerate();
        }
        // Poll for a lit panel. Boot time depends on the
        // storage contents and the clocks selected by the ROM and IDF.
        // First launch can migrate a full legacy save. Price a complete
        // 64 KiB of 64-byte programs and three 64 KiB erases.
        let polls = if unit.flash.program_us > 1000 {
            340
        } else {
            100
        };
        for _ in 0..polls {
            device.run(50);
            if device.lit() {
                eprintln!("lit at {} ms", device.machine.bus.cycles / MS);
                return device;
            }
        }
        let b = device.board.borrow();
        if b.display_on() && matches!(b.backlight(&device.machine.bus), Some((_, 0))) {
            panic!("panel enabled but dark: check the G38 backlight duty");
        }
        panic!(
            "no lit frame in {polls} polls, panel={} backlight={:?} rejected SPI={} UART={}",
            b.display_on(),
            b.backlight(&device.machine.bus),
            b.rejected_spi,
            String::from_utf8_lossy(&device.machine.console.uart0)
        );
    }
    fn lit(&self) -> bool {
        let board = self.board.borrow();
        board.display_on()
            && board
                .backlight(&self.machine.bus)
                .is_some_and(|(hz, duty)| hz > 0. && duty > 0)
    }
    fn start_walking(&self) {
        self.board.borrow_mut().imu.acceleration = |time| {
            let phase =
                std::f64::consts::TAU * 2.0 * (time % (MS * 1000)) as f64 / (MS * 1000) as f64;
            [0., 0., 1. + 0.52 * phase.sin()]
        };
    }
    fn run(&mut self, ms: u64) {
        let machine = &mut self.machine;
        let until = machine.bus.cycles + ms * MS;
        if let Err(stop) = self.time.run_to(machine, until) {
            panic!(
                "stop {stop:?} at {} ms pc {:x}/{:x} {}",
                machine.bus.cycles / MS,
                machine.cores[0].pc,
                machine.cores[1].pc,
                String::from_utf8_lossy(&machine.console.uart0)
            );
        }
        assert_eq!(machine.reboots, 0);
        let board = self.board.borrow();
        assert!(
            board.violations.is_empty(),
            "check K150 device configuration and timing: {:?}",
            board.violations
        );
        assert!(
            board.imu.violations.is_empty(),
            "check BMI270 initialization: {:?}",
            board.imu.violations
        );
        assert!(
            !board.imu.unsupported_fifo,
            "extend the BMI270 model for this FIFO format"
        );
        assert!(
            !board.imu.unknown_image,
            "verify the uploaded BMI270 image against the Bosch profile"
        );
    }
    fn screen(&self, name: &str) -> Vec<u16> {
        assert!(self.lit(), "{name} requires a lit display");
        let frame = self.board.borrow().frame();
        let path = output(&format!("{name}.png"));
        esp_soc::png::write_png_rgb565(path.to_str().unwrap(), &frame, 240, 135, 2).unwrap();
        frame
    }
    fn enumerate(&mut self) {
        self.seq = 0;
        let usb = &mut self.machine.bus.periph.usb;
        assert!(usb.bus_reset() && usb.set_address(1) && usb.configure());
    }
    fn cable(&mut self, on: bool) {
        self.machine.bus.set_usb_serial_host(on);
        self.board.borrow_mut().pm.vbus = on;
        if on {
            self.enumerate();
        }
    }
    fn status(&mut self, mode: u8) -> Vec<u8> {
        let out = self.request(wire::STATUS, &[]);
        assert!(out.len() >= 225);
        assert_eq!(&out[64..70], &[2, 5, 0, 0, 0, self.serial]);
        assert_eq!(out[70], mode);
        assert_eq!(u16::from_le_bytes([out[71], out[72]]), 3900);
        out
    }
    fn upload(&mut self, at: usize, page: &[u8]) {
        let mut p = (at as u32).to_le_bytes().to_vec();
        p.extend(page);
        assert!(self.request(wire::WRITE, &p).is_empty());
    }
    fn request(&mut self, op: u8, payload: &[u8]) -> Vec<u8> {
        self.exchange(op, payload, 0)
    }
    fn exchange(&mut self, op: u8, payload: &[u8], expected: u8) -> Vec<u8> {
        assert!(self.machine.bus.periph.usb.configured());
        // Desktop discovers a port with STATUS before issuing other requests.
        if self.seq == 0 && op != wire::STATUS {
            self.request(wire::STATUS, &[]);
        }
        let timeout = wire::request_timeout(self.seq != 0, op, payload);
        self.seq += 1;
        let request = wire::frame(op, self.seq, payload);
        self.machine.console.usb.clear();
        self.machine.bus.periph.usb.host_input(&request);
        let mut decoder = wire::Decoder::default();
        for poll in 1..=timeout.as_millis() / 10 {
            self.run(10);
            if poll % 100 == 0 {
                if let Some(log) = &self.machine.bus.flash_log {
                    eprintln!(
                        "USB op {op} at {} s, {} completed flash changes, flash available={}",
                        poll / 100,
                        log.len(),
                        self.machine.bus.flash_available()
                    );
                }
            }
            for byte in self.machine.console.usb.drain(..) {
                if let Some(raw) = decoder.push(byte) {
                    if poll >= 10 {
                        eprintln!(
                            "USB op {op} reply observed at {} ms (budget {timeout:?})",
                            poll * 10
                        );
                    }
                    assert_eq!(raw[3], op);
                    assert_eq!(raw[4..6], self.seq.to_le_bytes());
                    assert_eq!(
                        raw[8], expected,
                        "unexpected USB status {} for op {op}",
                        raw[8]
                    );
                    return raw[9..raw.len() - 4].to_vec();
                }
            }
        }
        panic!(
            "USB timeout {timeout:?} op {op} request {} flash available={} rx {} tx {} int {:x}/{:x}",
            self.seq, self.machine.bus.flash_available(),
            self.machine.bus.periph.usb.rx_packets.len(),
            self.machine.bus.periph.usb.tx_fifo.len(),
            self.machine.bus.periph.usb.int_raw,
            self.machine.bus.periph.usb.int_ena
        )
    }
    // Read in arbitrary USB pages from the foreground firmware. Keep
    // the synthetic record for the same replay path as Desktop uses.
    fn report(&mut self, name: &str, result: u8, saved: bool) -> optical::Traffic {
        let all = self.fetch_report(name);
        let record = swir::parse(&all).expect("Desktop can parse the exported record");
        let summary = record.header;
        let mut checks = [0; 3];
        for turn in &record.events {
            let [_, b] = turn
                .instrument
                .expect("Export the G5 checks for every turn");
            if matches!(turn.kind, swir::Kind::Sent | swir::Kind::Failed) {
                checks[b as usize] += 1;
            }
        }
        eprintln!(
            "{name} used {} calibration queries, G5 checks {checks:?} (centered, retuned, kept), retained {} samples",
            record.queries.len(),
            record.samples.len()
        );
        assert_eq!(
            summary[5] & 14,
            u8::from(saved) << 1,
            "Save status or a truncated report"
        );
        assert_eq!(summary[6], result, "{name} local result");
        assert_eq!(summary[7], 0, "{name} radio fault");
        let size = all.len();
        let heap = u32::from_le_bytes(all[36..40].try_into().unwrap());
        let stack = u32::from_le_bytes(all[40..44].try_into().unwrap());
        eprintln!("{name} report {size} bytes, {heap} free heap and {stack} stack at low water");
        assert!(
            heap > 8192 && stack > 1024,
            "Leave space for runtime variation in Connect"
        );
        if let Some(profile) = self.service {
            optical::check_cadence(&record, profile);
        }
        optical::Traffic::from_report(record)
    }
    fn fetch_report(&mut self, name: &str) -> Vec<u8> {
        let status = self.status(0);
        let summary = &status[267..299];
        assert_eq!(&summary[..5], b"SWIR\x01");
        let size = u32::from_le_bytes(summary[16..20].try_into().unwrap()) as usize;
        assert!((88..=swir::MAX_BYTES).contains(&size));
        let mut all = Vec::new();
        while all.len() < size {
            let mut p = summary[8..16].to_vec();
            p.extend((all.len() as u32).to_le_bytes());
            let page = self.request(wire::REPORT, &p);
            assert!(!page.is_empty() && all.len() + page.len() <= size);
            all.extend(page);
        }
        assert_eq!(&all[..32], summary);
        fs::write(output(&format!("{name}.swir")), &all).unwrap();
        all
    }
    fn import(&mut self, image: &[u8]) {
        save::verify(image);
        for (i, page) in image.chunks(wire::CHUNK).enumerate() {
            self.upload(i * wire::CHUNK, page);
        }
    }
    // A Desktop export first asks the running game to checkpoint. To
    // inspect what would survive a cut *now*, read the NOR array directly.
    fn retained(&self) -> Vec<u8> {
        let (image, _) = journal::decode_current(&self.machine.bus.flash[WALKER..])
            .expect("The installed game must be durable before the next request");
        save::verify(&image);
        image
    }
    fn export(&mut self) -> Vec<u8> {
        let mut image = vec![];
        for at in (0..wire::SAVE_SIZE).step_by(wire::CHUNK) {
            let n = wire::CHUNK.min(wire::SAVE_SIZE - at);
            let mut p = (at as u32).to_le_bytes().to_vec();
            p.extend((n as u16).to_le_bytes());
            let bytes = self.request(wire::READ, &p);
            assert_eq!(bytes.len(), n);
            image.extend(bytes);
        }
        save::verify(&image);
        image
    }
    fn press(&mut self, pin: u8) {
        let bus = &mut self.machine.bus;
        bus.schedule_gpio(bus.cycles, pin, Some(false)).unwrap();
        bus.schedule_gpio(bus.cycles + 120 * MS, pin, None).unwrap();
        self.run(560);
    }
}
fn main() {
    let name = env::args().nth(1).expect("Choose a scenario with sim/run");
    if name == "--list" {
        for (case, _) in cases::ALL {
            println!("{case}");
        }
        return;
    }
    let (_, run) = cases::ALL
        .iter()
        .find(|(case, _)| *case == name)
        .unwrap_or_else(|| panic!("Unknown scenario {name}"));
    run();
}
