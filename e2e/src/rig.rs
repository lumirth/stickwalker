use crate::board::{Motion, Panel, Pm, Stick};
use crate::energy;
use crate::optics::Optics;
use crate::speaker::{self, Speaker};
use crate::CYCLES_PER_MS;
use emu_core::bus::Bus;
use esp_soc::{SocBus, Stop};
use std::cell::RefCell;
use std::collections::VecDeque;
use std::fs;
use std::io::Write;
use std::path::Path;
use std::rc::Rc;

pub struct Rig {
    pub reference_wake: u64,
    pub speaker: Rc<RefCell<Speaker>>,
    pub machine: esp32s3::soc::Machine,
    pub pm: Rc<RefCell<Pm>>,
    pub panel: Rc<RefCell<Panel>>,
    pub imu: Rc<RefCell<Motion>>,
    pub optics: Rc<RefCell<Optics>>,
    pub energy: Rc<RefCell<energy::Components>>,
    obs_log: Option<ObsLog>,
    /// Per core: the cycle its instruction count last moved, and that count.
    last_retired: [Option<(u64, u64)>; 2],
}

/// The most a core may go without retiring an instruction while an interrupt
/// it would take is pending.
const FROZEN_LIMIT_CYCLES: u64 = CYCLES_PER_MS;

/// How long a core has retired nothing with an interrupt it would take
/// pending, given the last (cycle, count) seen. Such a core is not running
/// firmware: the emulator is charging it a stall.
fn frozen_for(last: Option<(u64, u64)>, now: u64, retired: u64, takeable: bool) -> (Option<(u64, u64)>, u64) {
    match last {
        Some((since, count)) if count == retired && takeable => (last, now - since),
        _ => (Some((now, retired)), 0),
    }
}

/// STICK_OBS_LOG output: observations, decoder states, and the next observation to copy.
struct ObsLog {
    observations: fs::File,
    states: fs::File,
    next: u32,
    last_state: Option<u64>,
    last_turn: u32,
}

impl Rig {
    pub fn new(rom: &[u8], image: &[u8], usb: bool, locked: bool, mv: u16) -> Result<Self, String> {
        Self::new_with_mac(rom, image, usb, locked, mv, None)
    }

    pub fn new_with_mac(
        rom: &[u8],
        image: &[u8],
        usb: bool,
        locked: bool,
        mv: u16,
        mac_override: Option<[u8; 6]>,
    ) -> Result<Self, String> {
        let optics = Rc::new(RefCell::new(Optics::new()));
        let speaker = Rc::new(RefCell::new(Speaker::new(55)));
        let pm = Rc::new(RefCell::new(Pm::new(mv, usb, locked, speaker.clone())));
        let panel = Rc::new(RefCell::new(Panel::new()));
        let imu = Rc::new(RefCell::new(Motion {
            chip_id: 0x24,
            sample: [0, 0, 16384],
            config_bytes: 0,
            status: 0,
            rate: 0,
            accelerometer: false,
            available_at: 0,
            advanced_power_save: true,
            access_after: 0,
            timing_violation: false,
            fresh: false,
            output: [0; 3],
            fifo: VecDeque::new(),
            fifo_enabled: false,
            fifo_stop: false,
            fifo_downs: 0,
            fifo_phase: 0,
            fifo_overflows: 0,
            clock_ppm: crate::knobs::var("STICK_IMU_PPM")
                .ok()
                .and_then(|s| s.parse().ok())
                .unwrap_or(0),
            clock_latch: 0,
            length_latch: 0,
            transactions: 0,
            bytes: 0,
        }));
        let mut mac = mac_override.unwrap_or([2, 5, 0, 0, 0, 1]);
        if mac_override.is_none() {
            if let Ok(value) = crate::knobs::var("STICK_MAC") {
                let bytes: Vec<u8> = value
                    .split(':')
                    .map(|byte| u8::from_str_radix(byte, 16))
                    .collect::<Result<_, _>>()
                    .map_err(|e| e.to_string())?;
                mac = bytes
                    .try_into()
                    .map_err(|_| "STICK_MAC needs six hex bytes")?;
            }
        }
        let mut machine = esp32s3::soc::machine(mac);
        machine.bus.set_psram_size(8 << 20)?;
        machine.bus.enforce_cache_disable = true;
        // The board idles at 10 MHz and raises the clock for infrared, and the LCD's SPI3
        // transfers take their wire time.
        machine.bus.model_cpu_clock = true;
        machine.bus.spi3_timing = true;
        // Register accesses cross the 80 MHz APB as on silicon.
        machine.bus.apb_timing = true;
        // Price LX7 branch and loop latency on CPU1, where infrared_measure.S runs.
        machine.cores[1].price_control = true;
        // STICK_PRICE_CPU0=1 prices CPU0 too, so the decoder and the protocol run at
        // their real cost against the sampler's readings.
        if crate::knobs::var_os("STICK_PRICE_CPU0").is_some() {
            machine.cores[0].price_control = true;
        }
        machine.dbg.stop_on_unimplemented = true;
        machine.load_rom(rom)?;
        machine.console.capture = true;
        machine.console.mask = 3;

        machine.write_flash(0, image)?;
        // GD25Q64E Rev 1.6, table 9.5 (-40..85 C), per command length.
        let maximum = crate::knobs::var("STICK_TIMING").unwrap_or_default() == "maximum";
        machine.bus.flash_first_cycles = if maximum { 70 } else { 40 } * 240;
        machine.bus.flash_next_cycles = if maximum { 12 * 240 } else { 600 };
        machine.bus.flash_sector_cycles = if maximum { 300_000 } else { 45_000 } * 240;
        machine.bus.flash_block_cycles = if maximum { 1_600_000 } else { 250_000 } * 240;
        // Pico package field used by the SDK's SPI flash initialization.
        machine.bus.periph.efuse.ram.write(0x50, 1 << 21);
        machine.bus.set_reset_cause(1);
        machine.bus.periph.usb.connected = usb;
        machine.bus.set_strap(0x0f);
        machine.bus.gpio_set_input(0, true);
        let energy = Rc::new(RefCell::new(energy::Components::default()));
        machine.bus.board = Box::new(Stick {
            pm: pm.clone(),
            panel: panel.clone(),
            imu: imu.clone(),
            optics: optics.clone(),
            now: 0,
            irq: false,
            edges: Vec::new(),
            energy: energy.clone(),
        });
        machine.bus.attach_board_devices();
        machine.boot_rom();
        Ok(Self {
            obs_log: None,
            last_retired: [None; 2],
            reference_wake: 0,
            energy,
            speaker,
            machine,
            pm,
            panel,
            imu,
            optics,
        })
    }

    pub fn symbol(&self, name: &str) -> Result<u32, String> {
        self.machine
            .symbols
            .iter()
            .find(|(_, value)| value.as_str() == name)
            .map(|(&addr, _)| addr)
            .ok_or_else(|| format!("Missing required firmware ELF symbol '{name}'"))
    }

    fn check_cores_retire(&mut self) -> Result<(), String> {
        use emu_core::Core as _;
        let now = self.machine.bus.cycles();
        for (i, core) in self.machine.cores.iter().enumerate().take(2) {
            let takeable = !self.machine.bus.sleeping && !core.waiting && core.check_interrupts_pending() != 0;
            let (last, stuck) = frozen_for(self.last_retired[i], now, core.insn_count(), takeable);
            self.last_retired[i] = last;
            if stuck >= FROZEN_LIMIT_CYCLES {
                return Err(format!(
                    "CPU{i} retired nothing for {} us at PC {:08x} with interrupts {:08x} pending and enabled: \
                     the emulator is charging it a stall backlog, not running firmware (bus penalties in machine.rs)",
                    stuck / 240, core.pc(), core.check_interrupts_pending()
                ));
            }
        }
        Ok(())
    }

    pub fn check_board_invariants(&self) -> Result<(), String> {
        if self.machine.bus.short_flash_sleep {
            return Err("Wake reversed VDD_SPI before the 2 ms flash power-down interval".into());
        }
        if self.optics.borrow().lcd_overlap {
            return Err("LCD SPI traffic overlapped optical sampling".into());
        }
        if self.imu.borrow().timing_violation {
            return Err("BMI270 accessed before its post-write settling time".into());
        }
        if self.pm.borrow().led_flashes != 0 {
            return Err("PM1 flashed its button-feedback LED".into());
        }
        if self.machine.bus.periph.usb.connected && self.machine.bus.sleeping {
            return Err("Firmware disabled USB reachability by sleeping on USB power".into());
        }
        if self.machine.bus.cache_disabled_faults != 0 {
            return Err(format!(
                "Detected {} flash access(es) while EXTMEM cache was disabled",
                self.machine.bus.cache_disabled_faults
            ));
        }
        Ok(())
    }

    pub fn run(&mut self, ms: u64) -> Result<(), String> {
        if self.pm.borrow().power_cut {
            return Ok(());
        }
        // Differential reference: an early RTC timer wake services the same
        // FIFO at the game's 16 Hz cadence while the motion trace advances.
        if crate::knobs::var_os("STICK_MOTION_REFERENCE").is_some()
            && self.machine.bus.sleeping
            && self.machine.bus.cycles() >= self.reference_wake
        {
            let period = 62_500 * 240;
            self.reference_wake = (self.machine.bus.cycles() / period + 1) * period;
            let rtc = &mut self.machine.bus.periph.rtc;
            rtc.ram.write(0x04, rtc.slow_ticks as u32);
            rtc.ram
                .write(0x08, (rtc.slow_ticks >> 32) as u32 | (1 << 16));
        }
        // Stop only on the emulator's 1 us horizon grid, so results don't depend on
        // where a run began.
        let grid = esp_soc::machine::HORIZON_GRID;
        let end = (self.machine.bus.cycles() + ms * CYCLES_PER_MS).next_multiple_of(grid);
        let upstream = self.optics.borrow().upstream.is_some();
        let clocked = upstream || crate::knobs::var_os("STICK_CONNECTION").is_some() || {
            let o = self.optics.borrow();
            o.timed && o.peer.as_ref().is_some_and(|p| p.is_retail_walker())
        };
        // Logging stops every millisecond too; stops on the grid don't change the run.
        let logged = crate::knobs::var_os("STICK_OBS_LOG").is_some() || crate::knobs::var_os("SIM_STOP_US").is_some();
        let stride = crate::knobs::var("SIM_STOP_US").ok().and_then(|v| v.parse::<u64>().ok()).map_or(
            if upstream { crate::optics::UPSTREAM_STEP } else { CYCLES_PER_MS },
            |us| us * 240,
        );
        self.machine.max_cycles = if clocked || logged {
            end.min((self.machine.bus.cycles() + stride).next_multiple_of(grid))
        } else {
            end
        };
        loop {
            match self.machine.run(u64::MAX) {
                Stop::Halted if self.machine.bus.cycles() >= self.machine.max_cycles => {
                    if clocked {
                        self.optics
                            .borrow_mut()
                            .advance_peer(self.machine.bus.cycles())?;
                    }
                    self.log_observations();
                    self.check_cores_retire()?;
                    if let Some(path) = crate::knobs::var_os("SIM_STOP_DUMP") {
                        use emu_core::Core as _;
                        use std::io::Write as _;
                        let c = self.machine.bus.cycles();
                        if c.is_multiple_of(240) {
                            let mut f = fs::OpenOptions::new().create(true).append(true).open(path).unwrap();
                            let _ = writeln!(f, "{c} {:08x} {} {:08x} {}", self.machine.cores[0].pc(), self.machine.cores[0].insn_count(),
                                self.machine.cores[1].pc(), self.machine.cores[1].insn_count());
                        }
                    }
                    if self.machine.bus.cycles() >= end {
                        break;
                    }
                    self.machine.max_cycles = end.min((self.machine.bus.cycles() + if clocked && !upstream { CYCLES_PER_MS } else { stride }).next_multiple_of(grid));
                }
                Stop::SwReset => {
                    if self.pm.borrow().power_cut {
                        break;
                    }
                    if !self.pm.borrow().usb
                        && !self.pm.borrow().download_mode
                        && self
                            .machine
                            .bus
                            .read32(0x6000_812c)
                            .map_err(|e| format!("{e:?}"))?
                            & 1
                            != 0
                    {
                        return Err(
                            "Software forced the downloader on battery outside PM1 download mode"
                                .into(),
                        );
                    }
                    self.machine.reboot();
                }
                other => return Err(format!("{other:?} at {:.6}s", self.machine.seconds())),
            }
        }
        self.check_board_invariants()
    }

    /// With STICK_OBS_LOG=FILE, append every new sampler observation from the
    /// receive ring, each 12-byte record prefixed by the bus cycle it was copied
    /// at, and the decoder's state with its read cursor, write count and receive
    /// turn to FILE.state, every millisecond and whenever a new receive turn
    /// starts (the driver rearms the decoder after each transmission), so a
    /// replay can start at any millisecond or turn. A second Stick in the same
    /// run writes FILE.1.
    /// The ring holds about 35 ms, so the 1 ms peer cadence never laps it.
    pub fn log_observations(&mut self) {
        static STICKS: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let Some(path) = crate::knobs::var_os("STICK_OBS_LOG") else { return };
        let find = |name: &str| self.machine.symbols.iter().find(|(_, n)| n.as_str() == name).map(|(&a, _)| a);
        let (Some(receiver), Some(stream), Some(decoder)) = (find("receiver"), find("capture_stream"), find("decoder")) else { return };
        let bus = &mut self.machine.bus;
        let (Ok(written), Ok(ring)) = (bus.read32_unpriced(receiver + 12), bus.read32_unpriced(stream + 12)) else { return };
        let turn = bus.read32_unpriced(receiver + 28).unwrap_or(0);
        let cycle = bus.cycles();
        let log = self.obs_log.get_or_insert_with(|| {
            let mut base = path.clone();
            let index = STICKS.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
            if index > 0 { base.push(format!(".{index}")); }
            let mut states = base.clone();
            states.push(".state");
            ObsLog {
                observations: fs::File::create(&base).expect("STICK_OBS_LOG"),
                states: fs::File::create(states).expect("STICK_OBS_LOG"),
                next: written,
                last_state: None,
                last_turn: turn,
            }
        });
        if log.last_state.is_none_or(|last| cycle >= last + crate::CYCLES_PER_MS) || turn != log.last_turn {
            log.last_state = Some(cycle);
            log.last_turn = turn;
            let mut state = cycle.to_le_bytes().to_vec();
            state.extend_from_slice(&bus.read32_unpriced(receiver + 16).unwrap_or(0).to_le_bytes());
            state.extend_from_slice(&written.to_le_bytes());
            state.extend_from_slice(&turn.to_le_bytes());
            for offset in 0..4096 {
                state.push(bus.read8_unpriced(decoder + offset).unwrap_or(0));
            }
            let _ = log.states.write_all(&state);
        }
        let mut out = Vec::new();
        for index in log.next.max(written.saturating_sub(8192))..written {
            out.extend_from_slice(&cycle.to_le_bytes());
            let at = ring + (index % 8192) * 12;
            for offset in 0..12 {
                out.push(bus.read8_unpriced(at + offset).unwrap_or(0));
            }
        }
        log.next = written;
        let _ = log.observations.write_all(&out);
    }

    pub fn usb_power(&mut self, connected: bool, battery_mv: u16) {
        let mut pm = self.pm.borrow_mut();
        pm.usb = connected;
        pm.battery_mv = battery_mv;
        if connected && pm.power_cut {
            pm.power_cut = false;
            pm.reset_requested = true;
        }
        // PM1 IRQ status 0x41 bits 0/1 are USB VIN insertion/removal.
        pm.registers[0x41] |= if connected { 1 << 0 } else { 1 << 1 };
        self.machine.bus.periph.usb.connected = connected;
    }

    pub fn connect_downloader_over_usb(&mut self) -> Result<(), String> {
        // esptool's USBJTAGSerialReset, ESP32-S3 TRM Table 33.4-3.
        self.machine.bus.usb_control_lines(false, false);
        self.machine.bus.usb_control_lines(true, false);
        self.machine.bus.usb_control_lines(true, true);
        self.machine.bus.usb_control_lines(false, true);
        self.run(180)?;
        self.machine.bus.usb_control_lines(false, false);
        Ok(())
    }

    pub fn stall_until_watchdog(&mut self) -> Result<(), String> {
        let pm = self.pm.borrow();
        let deadline = pm.watchdog_at.ok_or("PM1 watchdog was not armed")?;
        let resets = pm.resets;
        drop(pm);
        while self.machine.bus.cycles() < deadline {
            let remaining = deadline - self.machine.bus.cycles();
            let cycles = self
                .machine
                .bus
                .cpu_cycles_for_bus(remaining.min(1000 * CYCLES_PER_MS));
            self.machine.bus.tick(cycles as u32);
        }
        self.machine.bus.flush_ticks();
        if self.pm.borrow().resets != resets + 1 || !self.machine.bus.sw_reset() {
            return Err("PM1 failed to reset the hung processor".into());
        }
        self.machine.reboot();
        self.run(1200)
    }

    pub fn run_speaker(&mut self, ms: u64) -> Result<(), String> {
        for _ in 0..ms {
            self.run(1)?;
            speaker::observe(self);
        }
        Ok(())
    }

    pub fn switch(&mut self, key: &str, down: bool) {
        match key {
            "power" => {
                self.pm.borrow_mut().set_power_key(down);
            }
            "front" | "side" => {
                let mut pm = self.pm.borrow_mut();
                let pin = if key == "front" {
                    pm.front = down;
                    11
                } else {
                    pm.side = down;
                    12
                };
                drop(pm);
                self.machine.bus.gpio_set_input(pin, !down);
            }
            _ => panic!("Unknown switch {key}"),
        }
    }

    pub fn press(&mut self, key: &str) -> Result<(), String> {
        self.switch(key, true);
        self.run(200)?;
        self.switch(key, false);
        self.run(180)
    }

    pub fn press_fast(&mut self, key: &str) -> Result<(), String> {
        self.switch(key, true);
        self.run(35)?;
        self.switch(key, false);
        self.run(45)
    }

    pub fn center(&mut self) -> Result<(), String> {
        self.press("front")
    }

    pub fn chord(&mut self, first: &str, second: &str) -> Result<(), String> {
        self.switch(first, true);
        self.run(60)?;
        self.switch(second, true);
        self.run(55)?;
        self.switch(first, false);
        self.run(20)?;
        self.switch(second, false);
        self.run(210)
    }

    pub fn open_settings(&mut self) -> Result<(), String> {
        self.switch("power", true);
        self.run(1650)?;
        self.switch("power", false);
        self.run(200)
    }

    pub fn walk(&mut self, seconds: u32) -> Result<(), String> {
        let varied = crate::knobs::var("STICK_WALK_TRACE").is_ok_and(|value| value == "varied");
        let mut phase: f64 = 0.0;
        for sample in 0..seconds * 100 {
            let hz = if varied {
                [1.4, 2.0, 3.2][(sample as usize / 2400) % 3]
            } else {
                1.86
            };
            self.imu.borrow_mut().sample = [
                (2700.0 * phase.sin()) as i16,
                (5300.0 * phase.cos()) as i16,
                16384 + (3600.0 * phase.sin()) as i16,
            ];
            self.run(10)?;
            phase += std::f64::consts::TAU * hz / 100.0;
        }
        self.imu.borrow_mut().sample = [0, 0, 16384];
        Ok(())
    }

    pub fn frame(&self) -> Vec<u16> {
        self.panel.borrow().image(
            self.machine
                .bus
                .pwm_output(38)
                .is_some_and(|(duty, _)| duty > 0.0),
        )
    }

    pub fn snapshot(&self, dir: &Path, name: &str) -> Result<(), Box<dyn std::error::Error>> {
        let mut file = fs::File::create(dir.join(format!("{name}.ppm")))?;
        file.write_all(b"P6\n240 135\n255\n")?;
        for pixel in self.frame() {
            let r = ((pixel >> 11) * 255 / 31) as u8;
            let g = (((pixel >> 5) & 63) * 255 / 63) as u8;
            let b = ((pixel & 31) * 255 / 31) as u8;
            file.write_all(&[r, g, b])?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod frozen_tests {
    use super::*;

    #[test]
    fn a_core_that_retires_nothing_with_an_interrupt_pending_is_frozen() {
        let (last, _) = frozen_for(None, 0, 10, true);
        let (last, stuck) = frozen_for(last, FROZEN_LIMIT_CYCLES, 10, true);
        assert_eq!(stuck, FROZEN_LIMIT_CYCLES);
        // Retiring an instruction, or having nothing to take, starts over.
        assert_eq!(frozen_for(last, 2 * FROZEN_LIMIT_CYCLES, 11, true).1, 0);
        assert_eq!(frozen_for(last, 2 * FROZEN_LIMIT_CYCLES, 10, false).1, 0);
    }
}
