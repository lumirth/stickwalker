//! Two compiled StickWalker instances exchange their actual RMT light pulses.
use crate::optics::PathModel;
use crate::{Rig, CYCLES_PER_MS};
use emu_core::Bus;
use esp_soc::{SocBus, Stop};
use std::{env, error::Error, fs, path::Path, rc::Rc};

type Result<T> = std::result::Result<T, Box<dyn Error>>;

fn address(rig: &Rig, name: &str) -> Result<u32> {
    rig.machine
        .symbols
        .iter()
        .find(|(_, value)| value.as_str() == name)
        .map(|(&address, _)| address)
        .ok_or_else(|| format!("Missing {name}").into())
}

fn bytes(rig: &mut Rig, at: u32, length: u32) -> Result<Vec<u8>> {
    (at..at + length)
        .map(|i| {
            rig.machine
                .bus
                .read8(i)
                .map_err(|e| format!("{e:?}").into())
        })
        .collect()
}

struct Walkers([Rig; 2]);

impl Walkers {
    fn flush_rmt_ticks(rig: &mut Rig) {
        if rig.machine.bus.periph.rmt.is_running()
            || !rig.machine.bus.periph.rmt.started_symbols.is_empty()
            || !rig.machine.bus.periph.rmt.done.is_empty()
        {
            rig.machine.bus.flush_ticks();
        }
    }

    fn run(&mut self, ms: u64) -> Result<()> {
        let grid = esp_soc::machine::HORIZON_GRID;
        let end = (self.0.iter().map(|r| r.machine.bus.cycles()).max().unwrap() + ms * CYCLES_PER_MS)
            .next_multiple_of(grid);
        while self.0.iter().any(|r| r.machine.bus.cycles() < end) {
            // A Stick transmits with its own sampler paused, so any armed link needs short
            // slices, not only one whose waveform is running: otherwise a pulse can arrive
            // in the other Stick's past.
            let active = self.0.iter().any(|r| r.optics.borrow().timed);
            // Slices stay well within the optical channel latency and on the horizon grid.
            let slice = if active { 240 } else { 8160 };
            let min_cycle = self.0[0].machine.bus.cycles().min(self.0[1].machine.bus.cycles());
            let target = (min_cycle + slice).next_multiple_of(grid).min(end);
            for index in 0..2 {
                let rig = &mut self.0[index];
                if rig.machine.bus.cycles() >= target {
                    continue;
                }
                rig.machine.max_cycles = target;
                match rig.machine.run(u64::MAX) {
                    Stop::Halted => {}
                    other => return Err(format!("Walker {index}: {other:?}").into()),
                }
                Self::flush_rmt_ticks(rig);
                rig.log_observations();
            }
        }
        for rig in &mut self.0 {
            Self::flush_rmt_ticks(rig);
        }
        Ok(())
    }

    fn center(&mut self, stagger_ms: u64) -> Result<()> {
        if stagger_ms == 0 {
            for rig in &mut self.0 {
                rig.switch("front", true);
            }
            self.run(200)?;
            for rig in &mut self.0 {
                rig.switch("front", false);
            }
            self.run(180)
        } else if stagger_ms >= 200 {
            self.0[0].switch("front", true);
            self.run(200)?;
            self.0[0].switch("front", false);
            self.run(stagger_ms - 200)?;
            self.0[1].switch("front", true);
            self.run(200)?;
            self.0[1].switch("front", false);
            self.run(180)
        } else {
            self.0[0].switch("front", true);
            self.run(stagger_ms)?;
            self.0[1].switch("front", true);
            self.run(200u64.saturating_sub(stagger_ms))?;
            self.0[0].switch("front", false);
            self.run(stagger_ms)?;
            self.0[1].switch("front", false);
            self.run(180)
        }
    }

    fn connect(&mut self, stagger_ms: u64) -> Result<()> {
        for (index, rig) in self.0.iter_mut().enumerate() {
            let asleep = address(rig, "screen_asleep")?;
            if bytes(rig, asleep, 1)?[0] != 0 {
                rig.press("front")?;
                rig.run(500)?;
            }
            rig.center()?;
            rig.run(1000)?;
            let state = address(rig, "g_state")?;
            let view = rig
                .machine
                .bus
                .read8(state + 49)
                .map_err(|e| format!("{e:?}"))?;
            if view != 1 {
                let ir_result = rig
                    .machine
                    .bus
                    .read8(state + 45)
                    .map_err(|e| format!("{e:?}"))?;
                let sleeping = bytes(rig, asleep, 1)?[0];
                return Err(format!(
                    "Peer Connect was not selected from the game menu (walker {index}: view={view}, ir_result={ir_result}, asleep={sleeping})"
                )
                .into());
            }
        }
        let rx_addrs = [
            address(&self.0[0], "receiver")?,
            address(&self.0[1], "receiver")?,
        ];
        let opened_addrs = [
            address(&self.0[0], "opened")?,
            address(&self.0[1], "opened")?,
        ];
        for (rig, rx) in self.0.iter_mut().zip(rx_addrs) {
            rig.machine.bus.set_watch_sram_range(rx, rx + 98_432);
            rig.optics.borrow_mut().timed = true;
        }
        self.center(stagger_ms)?;
        let usb_poll = crate::knobs::var_os("STICK_USB_POLL_DURING_IR").is_some();
        let link = [
            address(&self.0[0], "eeprom_owner")?,
            address(&self.0[1], "eeprom_owner")?,
        ];
        let mut saw_open = [false; 2];
        for turn in 0..400 {
            if usb_poll && turn % 4 == 0 {
                self.0[0].machine.bus.serial_input(&host::protocol::frame(
                    host::protocol::STATUS,
                    turn as u16,
                    &[],
                ));
            }
            self.run(25)?;
            for i in 0..2 {
                let is_open = self.0[i]
                    .machine
                    .bus
                    .read8(opened_addrs[i])
                    .is_ok_and(|v| v != 0);
                if is_open {
                    saw_open[i] = true;
                } else if saw_open[i] && self.0[i].optics.borrow().timed {
                    self.0[i].optics.borrow_mut().set_timed(false);
                    self.0[i].machine.bus.set_watch_sram_range(0, 0);
                }
            }
            if turn % 40 == 0 {
                println!(
                    "Peer link {:.2}s: {} / {} transmitted frames, receivers {} / {}",
                    self.0[0].machine.seconds(),
                    self.0[0].optics.borrow().sent.len(),
                    self.0[1].optics.borrow().sent.len(),
                    if saw_open[0] { "opened" } else { "closed" },
                    if saw_open[1] { "opened" } else { "closed" }
                );
            }
            if self
                .0
                .iter_mut()
                .zip(link)
                .all(|(rig, at)| rig.machine.bus.read8(at).is_ok_and(|active| active == 0))
            {
                for rig in &mut self.0 {
                    rig.optics.borrow_mut().set_timed(false);
                    rig.machine.bus.set_watch_sram_range(0, 0);
                }
                return Ok(());
            }
        }
        for rig in &mut self.0 {
            rig.optics.borrow_mut().set_timed(false);
            rig.machine.bus.set_watch_sram_range(0, 0);
        }
        Err("Two walkers did not finish their exchange".into())
    }
}

pub fn run(
    mut first: Rig,
    rom: &[u8],
    elf: &[u8],
    second_flash: &[u8],
    output: &Path,
) -> Result<()> {
    let mut second_image = second_flash.to_vec();
    second_image[..crate::SAVE].copy_from_slice(&first.machine.bus.flash[..crate::SAVE]);
    let (usb_b, external_5v_b) = match crate::knobs::var("STICK_POWER_B")
        .or_else(|_| crate::knobs::var("STICK_POWER"))
        .as_deref()
    {
        Ok("battery") => (false, false),
        Ok("expansion") => (false, true),
        Ok("usb") => (true, false),
        Err(_) => (first.pm.borrow().usb, first.pm.borrow().external_5v),
        _ => return Err("Unknown STICK_POWER_B".into()),
    };
    let mut second = Rig::new_with_mac(rom, &second_image, usb_b, false, 3910, Some([2, 5, 0, 0, 0, 2]))?;
    second.pm.borrow_mut().external_5v = external_5v_b;
    if crate::knobs::var_os("STICK_CACHE_TIMING").is_some() {
        second
            .machine
            .bus
            .enable_approximate_cache(esp32s3::approximate_cache::CacheConfig::default());
        second.machine.bus.set_approximate_cache_fast_internal(true);
    }
    second.machine.add_symbols(elf)?;
    let path_b = match crate::knobs::var("STICK_IR_PATH_B").as_deref() {
        Ok("weak") => PathModel::Weak,
        Ok("weak-low-trip") => PathModel::WeakLowTrip,
        Ok("high-trip") => PathModel::HighTrip,
        Ok("wide-pad") => PathModel::WidePad,
        Ok("slow-pad") => PathModel::SlowPad,
        Ok("slow-pad-low-trip") => PathModel::SlowPadLowTrip,
        Ok("lamp-room") => PathModel::LampRoom,
        Ok("bright") => PathModel::Bright,
        Ok("daylight") => PathModel::Daylight,
        Ok("nominal") => PathModel::Nominal,
        Err(env::VarError::NotPresent) => first.optics.borrow().path,
        _ => return Err("Unknown STICK_IR_PATH_B".into()),
    };
    let stretch_b: Option<i64> = crate::knobs::var("STICK_TX_STRETCH_CYCLES_B")
        .ok()
        .map(|v| v.parse())
        .transpose()?;
    let skew_b: Option<i32> = crate::knobs::var("STICK_CLOCK_SKEW_PPM_B")
        .ok()
        .map(|v| v.parse())
        .transpose()?;
    let stagger_ms: u64 = crate::knobs::var("STICK_PEER_STAGGER_MS")
        .ok()
        .map(|v| v.parse())
        .transpose()?
        .unwrap_or(0);
    {
        let mut first_optics = first.optics.borrow_mut();
        first_optics.self_echo = true;
        let mut second_optics = second.optics.borrow_mut();
        second_optics.path = path_b;
        second_optics.self_echo = true;
        second_optics.tx_stretch_cycles = stretch_b.unwrap_or(first_optics.tx_stretch_cycles);
        second_optics.clock_skew_ppm = skew_b.unwrap_or(first_optics.clock_skew_ppm);
        if first_optics.stress_seed != 0 {
            second_optics.stress_seed = first_optics.stress_seed ^ 0x9e37_79b9;
        }
    }
    first.run(2200)?;
    second.run(2200)?;
    first.machine.bus.periph.rmt.stream_symbols = true;
    second.machine.bus.periph.rmt.stream_symbols = true;
    first.optics.borrow_mut().remote = Some(Rc::downgrade(&second.optics));
    second.optics.borrow_mut().remote = Some(Rc::downgrade(&first.optics));
    let mut pair = Walkers([first, second]);
    let eeprom = [
        address(&pair.0[0], "eeprom")?,
        address(&pair.0[1], "eeprom")?,
    ];
    let identities = [
        bytes(&mut pair.0[0], eeprom[0] + 0x83, 40)?,
        bytes(&mut pair.0[1], eeprom[1] + 0x83, 40)?,
    ];
    if identities[0] == identities[1] {
        return Err("Peer fixtures have the same device identity".into());
    }
    // Compact peers: the fixture clock starts closer to midnight, and the gift and the
    // day boundary are awaited by their effects (game home, save rolled over) instead of
    // fixed waits. All three links still run.
    let compact = crate::knobs::var_os("STICK_PEER_COMPACT").is_some();
    pair.connect(stagger_ms)?;
    let mut gifts = Vec::new();
    for index in 0..2 {
        let rig = &mut pair.0[index];
        let history = bytes(rig, eeprom[index] + 0xde24 + 8, 40)?;
        if history != identities[1 - index] {
            let state = address(rig, "g_state")?;
            let ir_result = rig
                .machine
                .bus
                .read8(state + 45)
                .map_err(|e| format!("{e:?}"))?;
            rig.snapshot(output, &format!("failed-peer-{index}"))?;
            fs::write(
                output.join(format!("failed-peer-{index}-console.txt")),
                &rig.machine.console.all,
            )?;
            uncouple(&pair.0);
            for (i, w) in pair.0.iter_mut().enumerate() {
                if let Ok(Some(raw)) = crate::management::read_trace(w) {
                    let _ = fs::write(output.join(format!("failed-peer-{i}.swtrace")), raw);
                }
                let _ = fs::write(
                    output.join(format!("failed-peer-{i}-wire.txt")),
                    w.optics
                        .borrow()
                        .sent
                        .iter()
                        .map(|wire| crate::peer::hex(wire) + "\n")
                        .collect::<String>(),
                );
            }
            return Err(format!("Walker {index} did not record its peer: result {ir_result}").into());
        }
        // (4000 + 3000) * 10 wraps at 16 bits before adding daily totals.
        // 4464 + 4500 + 3500 selects item 2 for A and item 3 for B.
        let expected = bytes(
            rig,
            eeprom[index] + 0x8f00 + 140 + 2 * (2 + index as u32),
            2,
        )?;
        let gift = bytes(rig, eeprom[index] + 0xcec8, 40)?;
        if gift[..2] != expected {
            return Err("Peer reward lost H8 16-bit arithmetic".into());
        }
        gifts.push(gift);
        rig.snapshot(output, &format!("peer-{index}"))?;
        if compact {
            // The peer gift plays out on its own; continue once the game is home again.
            let view = address(rig, "g_state")? + 49;
            let mut waited = 0;
            while bytes(rig, view, 1)?[0] != 0 {
                if waited >= 16_000 {
                    return Err("The peer gift never returned home".into());
                }
                rig.run(100)?;
                waited += 100;
            }
            println!("Peer gift returned home after {waited} ms");
        } else {
            rig.run(16000)?;
        }
    }
    let first_frames: Vec<_> = pair
        .0
        .iter()
        .map(|rig| rig.optics.borrow().sent.len())
        .collect();
    pair.connect(stagger_ms)?;
    for index in 0..2 {
        let rig = &mut pair.0[index];
        let history_at = eeprom[index] + 0xde24 + 8;
        if bytes(rig, history_at, 40)? == [0xff; 40] {
            return Err("The second encounter ran past midnight; start the fixture clock earlier".into());
        }
        let state = address(rig, "g_state")?;
        let ir_result = rig
            .machine
            .bus
            .read8(state + 45)
            .map_err(|e| format!("{e:?}"))?;
        let same_gift = bytes(rig, eeprom[index] + 0xcec8, 40)? == gifts[index];
        if ir_result != 5 || !same_gift {
            uncouple(&pair.0);
            for (i, w) in pair.0.iter_mut().enumerate() {
                if let Ok(Some(raw)) = crate::management::read_trace(w) {
                    let _ = fs::write(output.join(format!("failed-peer-{i}.swtrace")), raw);
                }
            }
            return Err(if same_gift {
                format!("The second same-day encounter was not recognised as already recorded (walker {index} result={ir_result})")
            } else {
                format!("The same peer awarded a second gift on the same day (walker {index} result={ir_result})")
            }
            .into());
        }
        let rig = &mut pair.0[index];
        crate::gameplay::dismiss_ir_result(rig)?;
        if compact {
            // Wait until this walker's save shows the new day, then settle as before.
            let mut waited = 0;
            while bytes(rig, history_at, 40)? != [0xff; 40] {
                if waited >= 60_000 {
                    return Err("Midnight never arrived".into());
                }
                rig.run(250)?;
                waited += 250;
            }
            rig.run(1000)?;
        } else {
            // The fixture starts one minute before midnight; both initial
            // encounters finish first, then this wait crosses the day boundary.
            rig.run(45000)?;
        }
        if bytes(rig, eeprom[index] + 0xde24 + 8, 40)? != [0xff; 40] {
            return Err("Midnight did not clear the peer identity history".into());
        }
        let archived = bytes(rig, eeprom[index] + 0xcef0, 4)?;
        let expected: u32 = if index == 0 { 4500 } else { 3500 };
        if archived != expected.to_be_bytes() {
            return Err("Midnight did not archive the previous day's steps".into());
        }
        let asleep = address(rig, "screen_asleep")?;
        if bytes(rig, asleep, 1)?[0] != 0 {
            rig.press("front")?;
        }
        rig.run(1000)?;
    }
    pair.connect(stagger_ms)?;
    let mut turnarounds = Vec::new();
    let mut apb_ops = Vec::new();
    let mut iram_fetches = Vec::new();
    let mut rtc_ops = Vec::new();
    let mut sram_reads = Vec::new();
    let mut sram_writes = Vec::new();
    let mut unfenced = Vec::new();
    let mut sim_ms = Vec::new();
    let mut ir_ms = Vec::new();
    let mut gpio_wait_cycles = Vec::new();
    for index in 0..2 {
        let rig = &mut pair.0[index];
        let receiver_addr = address(rig, "receiver")?;
        // Receiver.overflow_turn.
        let overflow_turn = rig
            .machine
            .bus
            .read32(receiver_addr + 32)
            .map_err(|e| format!("{e:?}"))?;
        if let Ok(addr) = rig.symbol("session_ring_peak") {
            if let Ok(peak) = rig.machine.bus.read32(addr) {
                println!("Walker {index} IR ring peak {peak} of 8192 ({:.0}%)", f64::from(peak) * 100.0 / 8192.0);
            }
        }
        if overflow_turn != 0 {
            if let Ok(Some(raw)) = { rig.optics.borrow_mut().remote = None; crate::management::read_trace(rig) } {
                let _ = fs::write(output.join(format!("failed-overflow-{index}.swtrace")), raw);
            }
            return Err(format!("Walker {index} suffered an IR ring overflow (turn {overflow_turn})").into());
        }
        if rig.machine.bus.unfenced_gpio5_recharges != 0 {
            return Err(format!(
                "Walker {index} detected {} unfenced GPIO5 recharge write(s) (missing memw)",
                rig.machine.bus.unfenced_gpio5_recharges
            ).into());
        }
        if rig.optics.borrow().coalesced_recharges != 0 {
            return Err(format!(
                "Walker {index} suffered {} coalesced GPIO5 recharge(s)",
                rig.optics.borrow().coalesced_recharges
            ).into());
        }
        if rig.machine.bus.cpu0_rtc_ops != 0 {
            return Err(format!(
                "Walker {index} performed {} CPU0 RTC access(es) during active IR sampling",
                rig.machine.bus.cpu0_rtc_ops
            ).into());
        }
        if rig.machine.bus.ir_sampling_cycles >= 24_000_000 {
            let writes_per_sec = rig.machine.bus.cpu0_shared_sram_writes
                .saturating_mul(240_000_000)
                / rig.machine.bus.ir_sampling_cycles;
            if writes_per_sec > 150_000 {
                return Err(format!(
                    "Walker {index} CPU0 shared-SRAM write rate during IR sampling ({writes_per_sec}/s) exceeded 150000/s contention budget"
                ).into());
            }
            let apb_per_sec = rig.machine.bus.cpu0_apb_ops
                .saturating_mul(240_000_000)
                / rig.machine.bus.ir_sampling_cycles;
            if apb_per_sec > 45_000 {
                return Err(format!(
                    "Walker {index} CPU0 APB access rate during IR sampling ({apb_per_sec}/s) exceeded 45000/s bus-quietness budget"
                ).into());
            }
            let iram_per_sec = rig.machine.bus.cpu0_iram_fetches
                .saturating_mul(240_000_000)
                / rig.machine.bus.ir_sampling_cycles;
            if iram_per_sec > 1_600_000 {
                return Err(format!(
                    "Walker {index} CPU0 IRAM fetch rate during IR sampling ({iram_per_sec}/s) exceeded 1600000/s contention budget"
                ).into());
            }
        }
        let min_turn = rig.optics.borrow().min_turnaround_us.ok_or_else(|| {
            format!("Walker {index} never observed a packet turnaround gap")
        })?;
        if min_turn < 250 {
            return Err(format!(
                "Walker {index} saw peer turnaround of only {min_turn} us (< 250 us guard)"
            )
            .into());
        }
        rig.check_board_invariants()?;
        turnarounds.push(Some(min_turn));
        apb_ops.push(rig.machine.bus.cpu0_apb_ops);
        iram_fetches.push(rig.machine.bus.cpu0_iram_fetches);
        rtc_ops.push(rig.machine.bus.cpu0_rtc_ops);
        sram_reads.push(rig.machine.bus.cpu0_shared_sram_reads);
        sram_writes.push(rig.machine.bus.cpu0_shared_sram_writes);
        unfenced.push(rig.machine.bus.unfenced_gpio5_recharges);
        sim_ms.push(rig.machine.bus.cycles() / CYCLES_PER_MS);
        ir_ms.push(rig.machine.bus.ir_sampling_cycles / CYCLES_PER_MS);
        gpio_wait_cycles.push(rig.machine.gpio_wait_cycles);
        if bytes(rig, eeprom[index] + 0xde24 + 8, 40)? != identities[1 - index]
            || bytes(rig, eeprom[index] + 0xcecc, 2)? == [0, 0]
        {
            let state = address(rig, "g_state")?;
            let res = rig.machine.bus.read8(state + 45).unwrap_or(255);
            uncouple(&pair.0);
            for (i, w) in pair.0.iter_mut().enumerate() {
                if let Ok(Some(raw)) = crate::management::read_trace(w) {
                    let _ = fs::write(output.join(format!("failed-midnight-{i}.swtrace")), raw);
                }
            }
            return Err(format!(
                "A peer could not earn a new gift after midnight (walker {index} result={res})"
            )
            .into());
        }
        fs::write(
            output.join(format!("peer-{index}-flash.bin")),
            &rig.machine.bus.flash,
        )?;
        fs::write(
            output.join(format!("peer-{index}-wire.txt")),
            rig.optics
                .borrow()
                .sent
                .iter()
                .map(|wire| crate::peer::hex(wire) + "\n")
                .collect::<String>(),
        )?;
        fs::write(
            output.join(format!("peer-{index}-console.txt")),
            &rig.machine.console.all,
        )?;
    }
    fs::write(output.join("peers.txt"), format!("first_exchange_frames={first_frames:?}\nmin_turnaround_us={turnarounds:?}\ncpu0_apb_ops={apb_ops:?}\ncpu0_iram_fetches={iram_fetches:?}\ncpu0_rtc_ops={rtc_ops:?}\ncpu0_sram_reads={sram_reads:?}\ncpu0_sram_writes={sram_writes:?}\nunfenced_recharges={unfenced:?}\nsim_ms={sim_ms:?}\nir_ms={ir_ms:?}\ngpio_wait_cycles={gpio_wait_cycles:?}\nmutual_history=true\ngift_wrap=true\nsame_day_suppressed=true\nmidnight_reset=true\n"))?;
    Ok(())
}

/// Reading a trace over USB advances one Stick alone; unlink the optics first so the
/// other Stick never receives light from its past.
fn uncouple(rigs: &[Rig]) {
    for rig in rigs {
        rig.optics.borrow_mut().remote = None;
    }
}
