// Observations only. The S3 owns oscillator phase, alarm and wake registers.
#[derive(Default)]
pub struct Sleep {
    pub single_tick: bool,
    pub advances: u64,
    pub timer: u32,
    pub gpio: u32,
}
impl Sleep {
    pub fn advance(&mut self, m: &mut esp32s3::Machine, until: u64) {
        let cause = m.bus.advance_light_sleep(until, self.single_tick);
        self.advances += 1;
        self.timer += (cause >> 3) & 1;
        self.gpio += (cause >> 2) & 1;
    }
}
