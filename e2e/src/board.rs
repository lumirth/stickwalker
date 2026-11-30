use crate::energy;
use crate::optics::Optics;
use crate::speaker::Speaker;
use crate::{CYCLES_PER_MS, PM_IRQ, SAVE};
use esp_periph::i2c::I2cDevice;
use esp_soc::board::{BoardEdge, BoardModel, SpiPins};
use esp_soc::devices::dcs_panel::DcsPanel;
use std::cell::RefCell;
use std::collections::VecDeque;
use std::rc::Rc;

pub struct Pm {
    pub registers: [u8; 256],
    pub battery_mv: u16,
    pub battery_sample_mv: u16,
    pub next_battery_sample: u64,
    pub usb: bool,
    pub usb_mv: u16,
    pub boost_mv: u16,
    pub external_5v: bool,
    pub boost_conflict: bool,
    pub boost_started: Option<u64>,
    pub power: bool,
    pub pressed: bool,
    pub press_started: u64,
    pub last_release: Option<u64>,
    pub reset_requested: bool,
    pub power_cut: bool,
    pub codec_cold: bool,
    pub codec_reset: bool,
    pub l3b_ready_at: u64,
    pub codec_unpowered_accesses: u32,
    pub led_flashes: u32,
    pub key_reads: u64,
    pub source_reads: u64,
    pub i2c_transactions: u64,
    pub last_key_read: u64,
    pub longest_key_gap: u64,
    pub now: u64,
    pub watchdog_at: Option<u64>,
    pub download_at: Option<u64>,
    pub boot_low_until: u64,
    pub download_mode: bool,
    pub resets: u32,
    pub front: bool,
    pub side: bool,
    pub speaker: Rc<RefCell<Speaker>>,
}

impl Pm {
    pub fn new(battery_mv: u16, usb: bool, locked: bool, speaker: Rc<RefCell<Speaker>>) -> Self {
        let mut registers = [0; 256];
        registers[0..4].copy_from_slice(&[0x50, 0x20, 5, 6]);
        registers[6] = 0x17;
        // 0x40 is PM1's documented 2.50 V default cutoff. Firmware keeps
        // its own reserve above the hardware threshold.
        registers[8] = 0x40;
        registers[0x49] = 0x2a | (u8::from(locked) << 7);
        Self {
            registers,
            battery_mv,
            battery_sample_mv: battery_mv,
            next_battery_sample: 0,
            usb,
            usb_mv: 5000,
            boost_mv: 5000,
            external_5v: false,
            boost_conflict: false,
            boost_started: None,
            power: false,
            pressed: false,
            press_started: 0,
            last_release: None,
            reset_requested: false,
            power_cut: false,
            codec_cold: true,
            codec_reset: false,
            l3b_ready_at: 0,
            codec_unpowered_accesses: 0,
            led_flashes: 0,
            key_reads: 0,
            source_reads: 0,
            i2c_transactions: 0,
            last_key_read: 0,
            longest_key_gap: 0,
            now: 0,
            watchdog_at: None,
            download_at: None,
            boot_low_until: 0,
            download_mode: false,
            resets: 0,
            front: false,
            side: false,
            speaker,
        }
    }

    pub fn read(&mut self, register: u8) -> u8 {
        match register {
            4 => {
                self.source_reads += 1;
                4 | u8::from(self.usb) | (u8::from(self.external_5v && !self.boost_on()) << 1)
            }
            0x22..=0x23 => self.battery_sample_mv.to_le_bytes()[usize::from(register - 0x22)],
            0x24..=0x25 => {
                if self.usb {
                    self.usb_mv.to_le_bytes()[usize::from(register - 0x24)]
                } else {
                    0
                }
            }
            0x48 => {
                self.key_reads += 1;
                self.longest_key_gap = self.longest_key_gap.max(self.now - self.last_key_read);
                self.last_key_read = self.now;
                u8::from(self.power) | (u8::from(std::mem::take(&mut self.pressed)) << 7)
            }
            0x26 | 0x27 => {
                let mv = self.rail_mv();
                if register == 0x26 {
                    mv as u8
                } else {
                    (mv >> 8) as u8
                }
            }
            _ => self.registers[usize::from(register)],
        }
    }

    pub fn write(&mut self, register: u8, mut value: u8) {
        if register == 0x49 {
            value |= self.registers[0x49] & 0x80;
        }
        let rail_was_on = self.rail();
        let cell = &mut self.registers[usize::from(register)];
        if matches!(register, 0x40..=0x42) {
            *cell &= value; // M5PM1 interrupt status is write-zero-to-clear.
        } else {
            *cell = value;
        }
        if register == 0x06 {
            if self.boost_on() {
                self.boost_started.get_or_insert(self.now);
            } else {
                self.boost_started = None;
            }
        }
        if register == 0x06 && self.external_5v && self.boost_on() {
            self.boost_conflict = true;
        }
        if !rail_was_on && self.rail() {
            self.l3b_ready_at = self.now + 10 * CYCLES_PER_MS;
        }
        if rail_was_on && !self.rail() {
            self.speaker.borrow_mut().codec.fill(0);
            self.codec_cold = true;
            self.codec_reset = false;
        }
        if matches!(register, 0x10 | 0x11 | 0x16) {
            let mut speaker = self.speaker.borrow_mut();
            if self.amp_on() {
                speaker.enabled_at.get_or_insert(self.now);
            } else {
                speaker.enabled_at = None;
            }
        }
        if register == 0x0a || register == 0x0b && value == 0xa5 {
            assert!(
                register != 0x0a || value != 0,
                "Firmware disabled the PM1 watchdog"
            );
            let seconds = u64::from(self.registers[0x0a]);
            self.watchdog_at = (seconds != 0).then_some(self.now + seconds * 1000 * CYCLES_PER_MS);
        }
        if register == 0x0c {
            match value {
                0xa1 => {
                    self.power_cut = true;
                    self.registers[0x06] &= !0x1e;
                    self.registers[0x10..=0x16].fill(0);
                    self.speaker.borrow_mut().enabled_at = None;
                }
                0xa2 => self.reset_requested = true,
                // HW5/SW6 dispatches SYS_CMD=3 to 0x080031d4: DL_LOCK
                // guards this entry too, not just the physical hold gesture.
                0xa3 if self.registers[0x49] & 0x80 == 0 => {
                    self.download_at = Some(self.now);
                }
                _ => {}
            }
        }
        if self.registers[0x16] & 0x55 == 0 && self.registers[0x17] & 1 == 0 {
            self.registers[0x40..=0x42].fill(0);
        }
    }

    pub fn irq(&self) -> bool {
        self.registers[0x16] & 0x0c == 4
            && (0..3).any(|bank| self.registers[0x40 + bank] & !self.registers[0x43 + bank] != 0)
    }

    pub fn reset_due(&mut self) -> bool {
        // Stop the CPU at the same board boundary as a physical power reset;
        // Rig keeps it off until a PM1 power-on event occurs.
        if self.power_cut {
            return true;
        }
        let download = self
            .download_at
            .is_some_and(|deadline| self.now >= deadline);
        let button_reset = std::mem::take(&mut self.reset_requested);
        if !download
            && !button_reset
            && !self
                .watchdog_at
                .is_some_and(|deadline| self.now >= deadline)
        {
            return false;
        }
        if download {
            self.download_at = None;
            self.boot_low_until = self.now + 500 * CYCLES_PER_MS;
        }
        self.download_mode = download;
        self.resets += 1;
        self.watchdog_at = None;
        self.registers[0x06] = 0x17;
        self.registers[0x0a..=0x0b].fill(0);
        self.registers[0x10..=0x16].fill(0);
        self.registers[0x40..=0x42].fill(0);
        if button_reset {
            self.registers[0x05] = 1 << 3;
        } else {
            self.registers[0x05] = 0;
        }
        let mut speaker = self.speaker.borrow_mut();
        speaker.enabled_at = None;
        speaker.codec.fill(0);
        self.codec_cold = true;
        self.codec_reset = false;
        true
    }

    pub fn set_power_key(&mut self, down: bool) {
        self.power = down;
        if down && self.power_cut {
            self.power_cut = false;
            self.reset_requested = true;
            return;
        }
        let keys = self.registers[0x49];
        if down {
            self.press_started = self.now;
            self.pressed = true;
            if keys & 0x80 == 0 && !self.download_mode {
                let seconds = 1 + u64::from((keys >> 3) & 3);
                self.download_at = Some(self.now + seconds * 1000 * CYCLES_PER_MS);
            }
            return;
        }
        self.download_at = None;
        let single_window = (125 * CYCLES_PER_MS) << ((keys >> 1) & 3);
        let double_window = (125 * CYCLES_PER_MS) << ((keys >> 5) & 3);
        if self.now - self.press_started > single_window {
            self.last_release = None;
            return;
        }
        // M5PM1-O (identity 50 20 05 4f) resets on a qualified click in download mode,
        // even if the same click is routed to the application in normal mode.
        if keys & 1 == 0 || self.download_mode {
            self.reset_requested = true;
        } else {
            self.registers[0x42] |= 1;
            if self.registers[0x16] & 0x0c == 4 {
                self.led_flashes += 1;
            }
        }
        if self
            .last_release
            .is_some_and(|last| self.now - last < double_window)
        {
            if self.registers[0x4a] & 1 == 0 {
                self.power_cut = true;
            } else {
                self.registers[0x42] |= 4;
                // PM1 SW6 selects its feedback mode from GPIO IRQ enable,
                // independently of the per-event interrupt masks.
                if self.registers[0x16] & 0x0c == 4 {
                    self.led_flashes += 1;
                }
            }
        }
        self.last_release = Some(self.now);
    }

    pub fn amp_on(&self) -> bool {
        self.registers[0x10] & self.registers[0x11] & 8 != 0 && self.registers[0x16] & 0xc0 == 0
    }

    pub fn rail_mv_at(&self, cycle: u64) -> u16 {
        if self.external_5v {
            return self.usb_mv;
        }
        let target = u64::from(self.boost_mv);
        self.boost_started.map_or(0, |start| {
            (cycle.saturating_sub(start) * target / (100 * CYCLES_PER_MS)).min(target) as u16
        })
    }

    pub fn rail_mv(&self) -> u16 {
        self.rail_mv_at(self.now)
    }

    pub fn boost_on(&self) -> bool {
        self.registers[0x06] & 8 != 0
    }

    pub fn rail(&self) -> bool {
        self.registers[0x10] & self.registers[0x11] & 4 != 0 && self.registers[0x16] & 0x30 == 0
    }
}

enum Chip {
    Power(Rc<RefCell<Pm>>),
    Motion(Rc<RefCell<Motion>>, Rc<RefCell<Pm>>),
    Codec(Rc<RefCell<Pm>>),
}

pub struct Motion {
    pub chip_id: u8,
    pub sample: [i16; 3],
    pub config_bytes: usize,
    pub status: u8,
    pub rate: u16,
    pub accelerometer: bool,
    pub available_at: u64,
    pub advanced_power_save: bool,
    pub access_after: u64,
    pub timing_violation: bool,
    pub fresh: bool,
    pub output: [i16; 3],
    pub fifo: VecDeque<u8>,
    pub fifo_enabled: bool,
    pub fifo_stop: bool,
    pub fifo_downs: u8,
    pub fifo_phase: u32,
    pub fifo_overflows: u64,
    pub clock_ppm: i32,
    pub clock_latch: u32,
    pub length_latch: usize,
    pub transactions: u64,
    pub bytes: u64,
}

impl Motion {
    fn sensor_time(&self, now: u64) -> u32 {
        ((now as u128 * 25_600 * (1_000_000 + self.clock_ppm) as u128
            / (240_000_000u128 * 1_000_000))
            & 0xffffff) as u32
    }

    pub fn period(&self) -> u64 {
        240_000_000u64 * 1_000_000 / (u64::from(self.rate) * (1_000_000 + self.clock_ppm) as u64)
    }

    pub fn advance(&mut self, now: u64) {
        if !self.accelerometer || self.rate == 0 {
            return;
        }
        while self.available_at <= now {
            self.output = self.sample;
            self.fresh = true;
            if self.fifo_enabled && self.fifo_phase.is_multiple_of(1 << self.fifo_downs) {
                if self.fifo.len() + 6 > 2048 {
                    self.fifo_overflows += 1;
                    if !self.fifo_stop {
                        for _ in 0..6 {
                            self.fifo.pop_front();
                        }
                    }
                }
                if self.fifo.len() + 6 <= 2048 {
                    for axis in self.output {
                        self.fifo.extend(axis.to_le_bytes());
                    }
                }
            }
            self.fifo_phase += 1;
            self.available_at += self.period();
        }
    }
}

struct Device {
    chip: Chip,
    register: u8,
    addressing: bool,
    write_guard_us: u64,
}

impl Device {
    fn new(chip: Chip) -> Self {
        Self {
            chip,
            register: 0,
            addressing: true,
            write_guard_us: 0,
        }
    }
}

impl I2cDevice for Device {
    fn pins(&self) -> Option<(u8, u8)> {
        Some((47, 48))
    }

    fn start(&mut self, read: bool) -> bool {
        self.addressing = !read;
        if let Chip::Power(pm) = &self.chip {
            pm.borrow_mut().i2c_transactions += 1;
        }
        match &self.chip {
            Chip::Codec(pm) => pm.borrow().rail(),
            Chip::Motion(imu, pm) => {
                let mut imu = imu.borrow_mut();
                imu.advance(pm.borrow().now);
                imu.transactions += 1;
                let ready = pm.borrow().now >= imu.access_after;
                imu.timing_violation |= !ready;
                ready
            }
            _ => true,
        }
    }

    fn write(&mut self, value: u8) -> bool {
        if let Chip::Motion(imu, _) = &self.chip {
            imu.borrow_mut().bytes += 1;
        }
        if self.addressing {
            self.register = value;
            self.addressing = false;
            return true;
        }
        match &mut self.chip {
            Chip::Power(pm) => pm.borrow_mut().write(self.register, value),
            Chip::Motion(imu, pm) => {
                let mut imu = imu.borrow_mut();
                self.write_guard_us =
                    self.write_guard_us
                        .max(if imu.advanced_power_save { 450 } else { 2 });
                match self.register {
                    0x5e => {
                        imu.config_bytes += 1;
                        return true;
                    }
                    0x59 if value == 1 && imu.config_bytes == 8192 => imu.status = 1,
                    0x7e if value == 0xb6 => {
                        imu.advanced_power_save = true;
                        self.write_guard_us = 450;
                        imu.config_bytes = 0;
                        imu.status = 0;
                        imu.accelerometer = false;
                        imu.fresh = false;
                        imu.fifo.clear();
                        imu.fifo_enabled = false;
                    }
                    0x7e if value == 0xb0 => imu.fifo.clear(),
                    0x45 => imu.fifo_downs = (value >> 4) & 7,
                    0x48 => imu.fifo_stop = value & 1 != 0,
                    0x49 => {
                        imu.fifo_enabled = value & 0x40 != 0;
                        imu.fifo.clear();
                        imu.fifo_phase = 0;
                    }
                    0x7c => {
                        imu.advanced_power_save = value & 1 != 0;
                        if imu.advanced_power_save {
                            self.write_guard_us = 450;
                        }
                    }
                    0x40 => {
                        imu.rate = match value & 0x0f {
                            6 => 25,
                            7 => 50,
                            8 => 100,
                            9 => 200,
                            _ => 0,
                        };
                        imu.available_at = (pm.borrow().now / imu.period() + 1) * imu.period();
                    }
                    0x7d => {
                        imu.accelerometer = value & 4 != 0;
                        if imu.accelerometer && imu.rate != 0 {
                            let period = imu.period();
                            imu.available_at =
                                ((pm.borrow().now + 2 * CYCLES_PER_MS) / period + 1) * period;
                        }
                        imu.fifo.clear();
                        imu.fresh = false;
                    }
                    _ => {}
                }
            }
            Chip::Codec(pm) => {
                let mut pm = pm.borrow_mut();
                if !pm.rail() || pm.now < pm.l3b_ready_at {
                    pm.codec_unpowered_accesses += 1;
                    return false;
                }
                if std::mem::take(&mut pm.codec_cold) {
                    return false;
                }
                if self.register == 0 && value & 0x1f == 0x1f {
                    pm.codec_reset = true;
                }
                if pm.codec_reset {
                    pm.speaker.borrow_mut().codec[usize::from(self.register)] = value;
                }
            }
        }
        self.register = self.register.wrapping_add(1);
        true
    }

    fn stop(&mut self) {
        if let Chip::Motion(imu, pm) = &self.chip {
            if self.write_guard_us != 0 {
                imu.borrow_mut().access_after = pm.borrow().now + self.write_guard_us * 240;
                self.write_guard_us = 0;
            }
        }
    }

    fn read(&mut self) -> u8 {
        let register = self.register;
        self.register = self.register.wrapping_add(1);
        match &self.chip {
            Chip::Power(pm) => pm.borrow_mut().read(register),
            Chip::Motion(imu, pm) => {
                let mut imu = imu.borrow_mut();
                let now = pm.borrow().now;
                imu.advance(now);
                imu.bytes += 1;
                match register {
                    0 => imu.chip_id,
                    3 => {
                        if imu.fresh {
                            0x80
                        } else {
                            0
                        }
                    }
                    0x21 => imu.status,
                    0x18..=0x1a => {
                        if register == 0x18 {
                            imu.clock_latch = imu.sensor_time(now);
                        }
                        (imu.clock_latch >> ((register - 0x18) * 8)) as u8
                    }
                    0x24 => {
                        imu.length_latch = imu.fifo.len();
                        imu.length_latch as u8
                    }
                    0x25 => (imu.length_latch >> 8) as u8,
                    0x26 => {
                        self.register = 0x26;
                        imu.timing_violation |= imu.advanced_power_save;
                        imu.fifo.pop_front().unwrap_or(0x80)
                    }
                    0x0c..=0x11 => {
                        let i = usize::from(register - 0x0c);
                        if i == 5 {
                            imu.fresh = false;
                        }
                        imu.output[i / 2].to_le_bytes()[i % 2]
                    }
                    _ => 0,
                }
            }
            Chip::Codec(pm) => pm.borrow().speaker.borrow().codec[usize::from(register)],
        }
    }
}

pub struct Panel {
    command: u8,
    lcmctrl: u8,
    pub lcd: DcsPanel,
    dc: bool,
    reset: bool,
    rail: bool,
    sleep_out: Option<u64>,
    pub premature: bool,
    shown_at: Option<u64>,
}

impl Panel {
    fn uninitialized() -> DcsPanel {
        let mut lcd = DcsPanel::st7789();
        lcd.gram.fill(0xdead);
        lcd
    }

    pub fn new() -> Self {
        Self {
            command: 0,
            lcmctrl: 0x2c,
            lcd: Self::uninitialized(),
            dc: false,
            reset: false,
            rail: false,
            sleep_out: None,
            premature: false,
            shown_at: None,
        }
    }

    pub fn synchronize(&mut self, powered: bool) {
        if self.rail && !powered {
            self.lcd = Self::uninitialized();
            self.lcmctrl = 0x2c;
            self.sleep_out = None;
            self.shown_at = None;
        }
        self.rail = powered;
    }

    pub fn send(&mut self, now: u64, bytes: &[u8]) {
        if !self.rail || !self.reset {
            return;
        }
        self.lcd.dc = self.dc;
        if self.dc {
            if self.command == 0xc0 {
                self.lcmctrl = bytes[0];
            }
            for &byte in bytes {
                self.lcd.byte(byte);
            }
        } else {
            for &cmd in bytes {
                self.command = cmd;
                if cmd == 0x11 {
                    self.sleep_out = Some(now);
                }
                if cmd == 0x10 || cmd == 0x28 {
                    self.shown_at = None;
                }
                if cmd == 0x29 {
                    if !self
                        .sleep_out
                        .is_some_and(|at| now >= at + 120 * CYCLES_PER_MS)
                    {
                        self.premature = true;
                        continue;
                    }
                    // M5GFX StickS3: 135x240 glass at (52,40) in 240x320 RAM.
                    for row in 40..280 {
                        if self.lcd.gram[row * 240 + 52..row * 240 + 187].contains(&0xdead) {
                            self.premature = true;
                        }
                    }
                    self.shown_at = Some(now);
                }
                self.lcd.byte(cmd);
            }
        }
    }

    pub fn image(&self, lit: bool) -> Vec<u16> {
        if !lit || !self.rail || self.shown_at.is_none() {
            return vec![0; 240 * 135];
        }
        let reverse = self.lcd.madctl & 0x80 != 0;
        (0..135)
            .flat_map(|y| {
                (0..240).map(move |x| {
                    let (column, row) = if reverse {
                        (52 + y, 279 - x)
                    } else {
                        (186 - y, 40 + x)
                    };
                    let pixel = self.lcd.gram[row * 240 + column];
                    // ST7789P3 LCMCTRL.XBGR XORs MADCTL.RGB. StickS3 glass
                    // uses BGR source order (M5GFX panel configuration).
                    if (self.lcd.madctl & 8 != 0) ^ (self.lcmctrl & 0x20 != 0) {
                        pixel
                    } else {
                        (pixel & 0x07e0) | ((pixel & 31) << 11) | ((pixel >> 11) & 31)
                    }
                })
            })
            .collect()
    }
}

impl Default for Panel {
    fn default() -> Self {
        Self::new()
    }
}

pub struct Stick {
    pub pm: Rc<RefCell<Pm>>,
    pub panel: Rc<RefCell<Panel>>,
    pub imu: Rc<RefCell<Motion>>,
    pub optics: Rc<RefCell<Optics>>,
    pub now: u64,
    pub irq: bool,
    pub edges: Vec<BoardEdge>,
    pub energy: Rc<RefCell<energy::Components>>,
}

impl BoardModel for Stick {
    fn name(&self) -> &'static str {
        "StickS3"
    }
    fn uses_spi_pins(&self) -> bool {
        true
    }
    fn uses_gpio_waveform(&self) -> bool {
        let optics = self.optics.borrow();
        optics.timed && optics.waveform_active
    }

    fn gpio_output_at(&mut self, cycle: u64, _changes: &[(u8, bool)], enabled: u64, output: u64) {
        let mut panel = self.panel.borrow_mut();
        panel.dc = output & (1 << 45) != 0;
        panel.reset = output & (1 << 21) != 0;
        self.optics.borrow_mut().drive(
            cycle,
            (enabled & (1 << 5) != 0).then_some(output & (1 << 5) != 0),
        );
    }

    fn pad_access_cycles(&mut self, cycle: u64, pin: u8) -> u32 {
        if pin == 5 {
            self.optics.borrow_mut().stall(cycle)
        } else {
            0
        }
    }

    fn pad_pull_at(&mut self, cycle: u64, pin: u8, pull: bool) {
        if pin == 5 {
            self.optics.borrow_mut().set_pull(cycle, pull);
        }
    }

    fn pad_mux_at(&mut self, cycle: u64, pin: u8, mux: u32) {
        if pin == 5 {
            self.optics.borrow_mut().set_mux(cycle, mux);
        }
    }

    fn pad_coalesced_recharge(&mut self, cycle: u64, pin: u8) {
        if pin == 5 {
            self.optics.borrow_mut().coalesced_recharge(cycle);
        }
    }

    fn pad_input_at(&mut self, cycle: u64, pin: u8, pull: bool) -> Option<bool> {
        if pin == 5 {
            let boost_on = self.pm.borrow().rail_mv_at(cycle) >= 4450;
            let mut optics = self.optics.borrow_mut();
            optics.boost_5v_on = boost_on;
            Some(optics.high(cycle, pull))
        } else {
            None
        }
    }

    fn pad_high_until(&mut self, cycle: u64, pin: u8) -> u64 {
        if pin == 5 { self.optics.borrow().fast_high_until(cycle) } else { 0 }
    }

    fn pad_input_static(&self, pin: u8) -> bool {
        pin != 5
    }

    fn pad_note_reads(&mut self, last: u64, pin: u8) {
        if pin == 5 {
            self.optics.borrow_mut().note_fast_reads(last);
        }
    }

    fn pad_gpio_in_at(&mut self, cycle: u64, pin: u8, _pull: bool) -> Option<bool> {
        if pin == 5 {
            let boost_on = self.pm.borrow().rail_mv_at(cycle) >= 4450;
            let mut optics = self.optics.borrow_mut();
            optics.boost_5v_on = boost_on;
            Some(optics.pin_high(cycle))
        } else {
            None
        }
    }

    fn pad_voltage_at(&mut self, cycle: u64, pin: u8) -> Option<f32> {
        if pin == 5 {
            let boost_on = self.pm.borrow().rail_mv_at(cycle) >= 4450;
            let mut optics = self.optics.borrow_mut();
            optics.boost_5v_on = boost_on;
            Some(optics.pad_voltage(cycle) as f32)
        } else {
            None
        }
    }

    fn rmt_symbol_started(&mut self, at: u64, pin: u8, word: u32, tick: u32) {
        let rail = self.pm.borrow().rail_mv_at(at);
        if pin == 46 && rail >= 4450 {
            let mut optics = self.optics.borrow_mut();
            optics.last_rail_mv = rail;
            optics.forward_symbol(at, word, tick);
        }
    }

    fn rmt_symbols(&mut self, end: u64, pin: u8, words: &[u32], tick: u32) {
        let rail = self.pm.borrow().rail_mv_at(end);
        if pin == 46 && rail >= 4450 {
            let mut optics = self.optics.borrow_mut();
            optics.last_rail_mv = rail;
            optics.transmit(end, words, tick);
        }
    }

    fn spi_transfer_pins(&mut self, _host: u8, pins: SpiPins, tx: &[u8], rx_len: usize) -> Vec<u8> {
        let mut panel = self.panel.borrow_mut();
        panel.synchronize(self.pm.borrow().rail());
        if pins.cs & (1 << 41) != 0 && pins.sclk & (1 << 40) != 0 && pins.mosi & (1 << 39) != 0 {
            let mut optics = self.optics.borrow_mut();
            // SPI is delivered after its wire time. A GPIO sample inside that
            // interval means LCD traffic overlapped physical IR acquisition.
            let start = self.now.saturating_sub(tx.len() as u64 * 8 * 6);
            if optics.last_sample_cycle > start && optics.last_sample_cycle <= self.now {
                optics.lcd_overlap = true;
            }
            panel.send(self.now, tx);
        }
        vec![0xff; rx_len]
    }

    fn flash_power_cut(&mut self, offset: usize, data: &[u8]) -> Option<usize> {
        let mut optics = self.optics.borrow_mut();
        if offset >= SAVE
            && optics.replies.len() >= 20
            && optics
                .cut
                .as_ref()
                .is_some_and(|cut| cut.matches(optics.commit_received, data))
        {
            optics.cut = None;
            optics.power_cut = true;
            return Some(data.len() / 2);
        }
        None
    }

    fn take_power_reset(&mut self) -> bool {
        let mut optics = self.optics.borrow_mut();
        if matches!(optics.cut, Some(crate::optics::TornWrite::Upload)) && optics.replies.len() >= 20
        {
            optics.cut = None;
            optics.power_cut = true;
            return true;
        }
        self.pm.borrow_mut().reset_due()
    }

    fn next_deadline(&self) -> Option<u64> {
        let pm = self.pm.borrow();
        [pm.watchdog_at, pm.download_at].into_iter().flatten().min()
    }

    fn advance_to(&mut self, cycle: u64) {
        self.energy
            .borrow_mut()
            .advance(cycle - self.now, &self.pm.borrow(), &self.imu.borrow());
        self.now = cycle;
        self.imu.borrow_mut().advance(cycle);
        let mut pm = self.pm.borrow_mut();
        pm.now = cycle;
        if cycle >= pm.next_battery_sample {
            pm.battery_sample_mv = pm.battery_mv;
            pm.next_battery_sample = cycle + 1000 * CYCLES_PER_MS;
        }
        self.panel.borrow_mut().synchronize(pm.rail());
        let irq = pm.irq();
        drop(pm);
        if self.irq != irq {
            self.irq = irq;
            self.edges.push(BoardEdge {
                cycle,
                pin: PM_IRQ,
                level: !irq,
            });
        }
    }

    fn input_levels(&self) -> Vec<(u8, bool)> {
        let pm = self.pm.borrow();
        vec![
            (0, pm.now >= pm.boot_low_until),
            (11, !pm.front),
            (12, !pm.side),
            (13, !pm.irq()),
        ]
    }

    fn take_edges(&mut self) -> Vec<BoardEdge> {
        std::mem::take(&mut self.edges)
    }

    fn i2c_devices(&mut self) -> Vec<(u8, u8, Box<dyn I2cDevice>)> {
        vec![
            (1, 0x6e, Box::new(Device::new(Chip::Power(self.pm.clone())))),
            (
                1,
                0x68,
                Box::new(Device::new(Chip::Motion(self.imu.clone(), self.pm.clone()))),
            ),
            (1, 0x18, Box::new(Device::new(Chip::Codec(self.pm.clone())))),
        ]
    }
}
