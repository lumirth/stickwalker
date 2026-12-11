mod board;
mod cases;
mod save;
mod sleep;
use save::WALKER;
#[path = "../../crates/sw-host/src/protocol/wire.rs"]
mod wire;
use esp32s3::Machine;
use esp_soc::{SocBus, Stop};
use std::{env, fs};
const MS: u64 = esp32s3::periph::CPU_HZ / 1000;
const FRONT: u8 = 11;
const SIDE: u8 = 12;

fn empty_flash() -> Vec<u8> {
    fs::read("../build/sim/firmware.bin").expect("Run sim/run to prepare the ROM and firmware")
}

fn paired_flash() -> Vec<u8> {
    let mut image = empty_flash();
    image[WALKER..WALKER + wire::SAVE_SIZE].copy_from_slice(&save::paired(12345));
    image
}

struct Device {
    machine: Machine,
    board: board::Shared,
    sleep: sleep::Sleep,
    seq: u16,
}
impl Device {
    fn paired() -> Self {
        Self::boot(&paired_flash(), true)
    }

    fn boot(image: &[u8], usb: bool) -> Self {
        let mut machine = esp32s3::machine([2, 5, 0, 0, 0, 1]);
        // Native defaults, independent of the user’s esp32sim environment.
        machine.vq_max = 1;
        machine.bb_max = 1;
        machine
            .load_rom(&fs::read(env::var("STICK_SIM_ROM").unwrap()).unwrap())
            .unwrap();
        machine.console.capture = true;
        machine.console.mask = 3;
        machine.dbg.stop_on_unimplemented = true;
        machine.write_flash(0, image).unwrap();
        machine.bus.set_reset_cause(1);
        machine.bus.set_strap(15);
        let board = board::Shared::default();
        board.borrow_mut().usb = usb;
        machine.bus.set_usb_serial_host(usb);
        machine.bus.board = Box::new(board::Stick(board.clone()));
        machine.bus.attach_board_devices();
        machine.boot_rom();
        let mut device = Self {
            machine,
            board,
            sleep: Default::default(),
            seq: 0,
        };
        device.run(900);
        device
    }
    fn start_walking(&self) {
        self.board
            .borrow_mut()
            .imu
            .start_walking(self.machine.bus.cycles);
    }
    fn run(&mut self, ms: u64) {
        let machine = &mut self.machine;
        machine.max_cycles = machine.bus.cycles + ms * MS;
        while machine.bus.cycles < machine.max_cycles {
            if machine.bus.periph.rtc.light_sleep_requested() {
                self.sleep.advance(machine, machine.max_cycles);
                continue;
            }
            let stop = machine.run_until(u64::MAX, |bus| bus.periph.rtc.light_sleep_requested());
            assert!(
                matches!(stop, Stop::Halted)
                    && (machine.bus.cycles >= machine.max_cycles
                        || machine.bus.periph.rtc.light_sleep_requested()),
                "stop {stop:?} pc {:x} {}",
                machine.cores[0].pc,
                String::from_utf8_lossy(&machine.console.uart0)
            );
            assert_eq!(machine.reboots, 0);
        }
    }
    fn screen(&self, name: &str) -> Vec<u16> {
        let frame = self.board.borrow().frame();
        let path = format!("../build/sim/{name}.png");
        esp_soc::png::write_png_rgb565(&path, &frame, 240, 135, 2).unwrap();
        frame
    }
    fn cable(&mut self, on: bool) {
        self.machine.bus.set_usb_serial_host(on);
        self.board.borrow_mut().usb = on;
    }
    fn status(&mut self, mode: u8) -> Vec<u8> {
        let out = self.request(wire::STATUS, &[]);
        assert!(out.len() >= 225);
        assert_eq!(&out[64..70], &[2, 5, 0, 0, 0, 1]);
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
        assert!(self.machine.bus.periph.usb.connected);
        self.seq += 1;
        let request = wire::frame(op, self.seq, payload);
        self.machine.console.usb.clear();
        self.machine.bus.periph.usb.host_input(&request);
        let mut decoder = wire::Decoder::default();
        for _ in 0..200 {
            self.run(10);
            for byte in self.machine.console.usb.drain(..) {
                if let Some(raw) = decoder.push(byte) {
                    assert_eq!(raw[3], op);
                    assert_eq!(raw[4..6], self.seq.to_le_bytes());
                    assert_eq!(raw[8], expected, "unexpected USB status for op {op}");
                    return raw[9..raw.len() - 4].to_vec();
                }
            }
        }
        panic!(
            "usb timeout op {op}, rx {} tx {} int {:x}/{:x}",
            self.machine.bus.periph.usb.rx_packets.len(),
            self.machine.bus.periph.usb.tx_fifo.len(),
            self.machine.bus.periph.usb.int_raw,
            self.machine.bus.periph.usb.int_ena
        )
    }
    fn import(&mut self, image: &[u8]) {
        save::verify(image);
        for (i, page) in image.chunks(wire::CHUNK).enumerate() {
            self.upload(i * wire::CHUNK, page);
        }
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
        self.machine.bus.gpio_set_input(pin, false);
        self.run(120);
        self.machine.bus.gpio_set_input(pin, true);
        self.run(440);
    }
}
fn main() {
    let args = env::args().skip(1).collect::<Vec<_>>();
    for name in &args {
        assert!(
            cases::ALL.iter().any(|(n, _)| n == name),
            "unknown scenario {name}"
        );
    }
    for (name, run) in cases::ALL {
        if !args.is_empty() && !args.iter().any(|n| n == name) {
            continue;
        }
        let start = std::time::Instant::now();
        eprintln!("Running {name}");
        run();
        eprintln!("Passed {name} ({:.2}s)", start.elapsed().as_secs_f64());
    }
}
