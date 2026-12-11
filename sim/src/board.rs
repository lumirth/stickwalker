use esp32s3::periph::CPU_HZ;
use esp_periph::i2c::I2cDevice;
use esp_soc::{
    board::{BoardModel, SpiPins},
    devices::dcs_panel::DcsPanel,
};
use std::{cell::RefCell, collections::VecDeque, rc::Rc};

pub type Shared = Rc<RefCell<Board>>;
pub struct Board {
    lcd: DcsPanel,
    reset: bool,
    pm: [u8; 256],
    codec: [u8; 256],
    pub usb: bool,
    pub power: bool,
    now: u64,
    pub imu: Imu,
    pub writes: Vec<(usize, Vec<u8>)>,
}

impl Default for Board {
    fn default() -> Self {
        Self {
            lcd: DcsPanel::st7789(),
            reset: false,
            pm: [0; 256],
            codec: [0; 256],
            usb: true,
            power: false,
            now: 0,
            writes: Vec::new(),
            imu: Imu::default(),
        }
    }
}
impl Board {
    pub fn display_on(&self) -> bool {
        self.pm[0x11] & 4 != 0 && self.lcd.on && !self.lcd.sleeping
    }
    // The 135 by 240 glass spans columns 52..187 and rows 40..280 of
    // ST7789 RAM. Present it in the landscape orientation selected by MADCTL.
    pub fn frame(&self) -> Vec<u16> {
        assert!(self.display_on(), "display off");
        let mut image = Vec::new();
        for y in 0..135 {
            for x in 0..240 {
                let (col, row) = if self.lcd.madctl & 0x80 != 0 {
                    (52 + y, 279 - x)
                } else {
                    (186 - y, 40 + x)
                };
                image.push(self.lcd.gram[row * 240 + col]);
            }
        }
        image
    }
}

// Only the accelerometer data path used by the StickS3. The sensor clock
// advances independently of reads. Keep samples aligned to its ODR grid.
#[derive(Default)]
pub struct Imu {
    config: usize,
    word: usize,
    ready: bool,
    period: u64,
    active: bool,
    buffered: bool,
    last: u64,
    fifo: VecDeque<u8>,
    sample: [u8; 6],
    fresh: bool,
    moving: bool,
    pub reads: u64,
    pub drained: u64,
}
impl Imu {
    pub fn start_walking(&mut self, now: u64) {
        self.advance(now);
        self.moving = true;
    }
    fn advance(&mut self, now: u64) {
        if !self.active || self.period == 0 {
            self.last = now;
            return;
        }
        while (self.last / self.period + 1) * self.period <= now {
            self.last = (self.last / self.period + 1) * self.period;
            // A stationary 1 g baseline, then a 2 Hz vertical oscillation.
            // Steps can only come from the firmware running its pedometer.
            let phase = std::f64::consts::TAU * 2.0 * (self.last % CPU_HZ) as f64 / CPU_HZ as f64;
            let z = if self.moving {
                16384. + 8500. * phase.sin()
            } else {
                16384.
            };
            self.sample[4..].copy_from_slice(&(z as i16).to_le_bytes());
            self.fresh = true;
            if self.buffered {
                if self.fifo.len() >= 2046 {
                    self.fifo.drain(..6);
                }
                self.fifo.extend(self.sample);
            }
        }
    }
    fn write(&mut self, reg: u8, v: u8) {
        match reg {
            0x7e if v == 0xb6 => {
                *self = Self {
                    moving: self.moving,
                    ..Default::default()
                }
            }
            0x7e if v == 0xb0 => self.fifo.clear(),
            0x59 if v == 0 => self.config = 0,
            0x5b => self.word = usize::from(v & 15),
            0x5c => {
                self.word |= usize::from(v) << 4;
                assert_eq!(self.word * 2, self.config, "non-contiguous BMI270 upload");
            }
            0x5e => {
                assert_eq!(
                    v,
                    include_bytes!("../../main/board/bmi270_config.bin")[self.config]
                );
                self.config += 1
            }
            0x59 if v == 1 => self.ready = self.config == 8192,
            0x40 => {
                self.period = match v & 15 {
                    6 => CPU_HZ / 25,
                    7 => CPU_HZ / 50,
                    _ => panic!("unsupported ODR {v}"),
                }
            }
            0x49 => self.buffered = v & 0x40 != 0,
            0x7d => self.active = v & 4 != 0 && self.ready,
            _ => (),
        }
    }
    fn read(&mut self, reg: u8, clock: u64) -> u8 {
        match reg {
            0 => 0x24,
            3 => u8::from(self.fresh) << 7,
            0x0c..=0x11 => {
                if reg == 0x11 {
                    self.reads += 1;
                    self.fresh = false;
                }
                self.sample[reg as usize - 0x0c]
            }
            0x18..=0x1a => (clock / (CPU_HZ / 25600)).to_le_bytes()[reg as usize - 0x18],
            0x21 => self.ready as u8,
            0x24..=0x25 => self.fifo.len().to_le_bytes()[reg as usize - 0x24],
            0x26 => {
                self.drained += 1;
                self.fifo.pop_front().expect("FIFO underrun")
            }
            _ => 0,
        }
    }
}
struct Device {
    board: Shared,
    addr: u8,
    reg: u8,
    select: bool,
    clock: u64,
}
impl I2cDevice for Device {
    fn pins(&self) -> Option<(u8, u8)> {
        Some((47, 48))
    }
    fn start(&mut self, read: bool) -> bool {
        self.select = !read;
        let mut b = self.board.borrow_mut();
        self.clock = b.now;
        if self.addr == 0x68 {
            b.imu.advance(self.clock);
        }
        self.addr != 0x18 || b.pm[0x11] & 4 != 0
    }
    fn write(&mut self, v: u8) -> bool {
        if self.select {
            self.select = false;
            self.reg = v;
            return true;
        }
        let mut b = self.board.borrow_mut();
        let i = self.reg as usize;
        match self.addr {
            0x68 => b.imu.write(self.reg, v),
            0x6e => {
                // A power cycle must redraw the glass. Discard stale panel RAM.
                if i == 0x11 && b.pm[i] & 4 != 0 && v & 4 == 0 {
                    b.lcd = DcsPanel::st7789();
                }
                b.pm[i] = v;
            }
            _ => b.codec[i] = v,
        }
        if self.reg != 0x5e {
            self.reg = self.reg.wrapping_add(1);
        }
        true
    }
    fn read(&mut self) -> u8 {
        let mut b = self.board.borrow_mut();
        let r = self.reg;
        if r != 0x26 {
            self.reg = self.reg.wrapping_add(1);
        }
        match self.addr {
            0x68 => b.imu.read(r, self.clock),
            0x6e => match r {
                4 => 4 | b.usb as u8,
                0x22 | 0x23 => 3900u16.to_le_bytes()[r as usize - 34],
                0x48 => b.power as u8,
                _ => b.pm[r as usize],
            },
            _ => b.codec[r as usize],
        }
    }
}
pub struct Stick(pub Shared);
impl BoardModel for Stick {
    fn name(&self) -> &'static str {
        "StickS3"
    }
    fn flash_changed(&mut self, at: usize, bytes: &[u8]) {
        self.0.borrow_mut().writes.push((at, bytes.to_vec()));
    }
    fn input_levels(&self) -> Vec<(u8, bool)> {
        vec![(0, true), (11, true), (12, true)]
    }
    fn advance_to(&mut self, cycle: u64) {
        self.0.borrow_mut().now = cycle;
    }
    fn gpio_output_at(&mut self, _: u64, _: &[(u8, bool)], _: u64, out: u64) {
        let mut b = self.0.borrow_mut();
        b.reset = out & (1 << 21) != 0;
        b.lcd.dc = out & (1 << 45) != 0;
        if !b.reset && b.lcd.on {
            b.lcd.reset();
        }
    }
    fn uses_spi_pins(&self) -> bool {
        true
    }
    fn spi_transfer_pins(&mut self, _: u8, p: SpiPins, tx: &[u8], n: usize) -> Vec<u8> {
        let mut b = self.0.borrow_mut();
        if p.cs & (1 << 41) != 0
            && p.sclk & (1 << 40) != 0
            && p.mosi & (1 << 39) != 0
            && b.reset
            && b.pm[0x11] & 4 != 0
        {
            for &v in tx {
                b.lcd.byte(v);
            }
        }
        vec![0xff; n]
    }
    fn i2c_devices(&mut self) -> Vec<(u8, u8, Box<dyn I2cDevice>)> {
        [0x6e, 0x68, 0x18]
            .into_iter()
            .map(|addr| {
                (
                    1,
                    addr,
                    Box::new(Device {
                        board: self.0.clone(),
                        addr,
                        reg: 0,
                        select: false,
                        clock: 0,
                    }) as Box<dyn I2cDevice>,
                )
            })
            .collect()
    }
}
