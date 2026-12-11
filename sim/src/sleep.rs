// S3 light sleep. See ESP-IDF rtc_sleep_start and soc/rtc_cntl_reg.h.
// The digital domain is stopped. Only the RTC and off-chip board advance.
use esp32s3::Machine;

const DIV: u64 = esp32s3::periph::CPU_HZ / esp_periph::RTC_SLOW_HZ;
#[derive(Default)]
pub struct Sleep {
    since: Option<u64>,
    fraction: u64,
    pub single_tick: bool,
    pub advances: u64,
    pub timer: u32,
    pub gpio: u32,
}
impl Sleep {
    pub fn advance(&mut self, m: &mut Machine, until: u64) {
        let bus = &mut m.bus;
        bus.flush_ticks();
        let rtc = &mut bus.periph.rtc;
        let enables = rtc.ram.read(0x3c) >> 15;
        let high = rtc.ram.read(8);
        let alarm = u64::from(high & 0xffff) << 32 | u64::from(rtc.ram.read(4));
        let armed = enables & 8 != 0 && high & (1 << 16) != 0;
        let pins = &bus.periph.gpio;
        let button = enables & 4 != 0
            && (0..pins.pins).any(|pin| {
                let cfg = pins.pin[pin as usize];
                cfg & (1 << 10) != 0
                    && match cfg >> 7 & 7 {
                        4 => !pins.level(pin),
                        5 => pins.level(pin),
                        _ => false,
                    }
            });
        let minimum =
            *self.since.get_or_insert(rtc.slow_ticks) + u64::from(rtc.ram.read(0x2c) >> 8 & 255);
        let wake = if button {
            minimum
        } else if armed {
            alarm.max(minimum)
        } else {
            u64::MAX
        };
        let ticks = wake.saturating_sub(rtc.slow_ticks);
        self.advances += 1;
        let ticks = if self.single_tick {
            ticks.min(1)
        } else {
            ticks
        };
        let delta =
            (until - bus.cycles).min(ticks.saturating_mul(DIV).saturating_sub(self.fraction));
        bus.cycles += delta;
        bus.board.advance_to(bus.cycles);
        self.fraction += delta;
        rtc.slow_ticks += self.fraction / DIV;
        self.fraction %= DIV;
        if rtc.slow_ticks < minimum || !(button || (armed && rtc.slow_ticks >= alarm)) {
            return;
        }
        let timer = armed && rtc.slow_ticks >= alarm;
        self.timer += timer as u32;
        self.gpio += button as u32;
        rtc.ram
            .write(0x130, (timer as u32) << 3 | (button as u32) << 2);
        rtc.ram.write(0x18, rtc.ram.read(0x18) & !(1 << 31));
        rtc.ram.write(0x44, rtc.ram.read(0x44) | 1);
        self.since = None;
    }
}
