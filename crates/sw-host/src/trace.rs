use crate::usb::{Diagnostics, Info, IrTelemetry, Link};
use anyhow::{Result, bail, ensure};

pub const MAGIC: &[u8; 4] = b"SWTR";
/// Version 2 keeps version 1's layout; the decoder snapshot fields changed
/// with the slot receiver, and version 1 captures read them as zero.
pub const VERSION: u8 = 2;
pub const HEADER_SIZE: usize = 128;
pub const EVENT_SIZE: usize = 16;
pub const OBS_SIZE: usize = 12;
pub const MAX_EVENTS: usize = 512;
pub const MAX_OBS: usize = 2048;
pub const MAX_DECODER_STATE: usize = 4096;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SnapshotReason {
    None,
    Quiet,
    Rx,
    Error,
}

impl SnapshotReason {
    fn from_u8(v: u8) -> Self {
        match v {
            1 => Self::Quiet,
            2 => Self::Rx,
            3 => Self::Error,
            _ => Self::None,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::None => "none",
            Self::Quiet => "quiet",
            Self::Rx => "rx",
            Self::Error => "error",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EventKind {
    Open,
    Tx,
    RxPacket,
    RxError,
    Reconfig,
    Close,
    Unknown(u8),
}

impl EventKind {
    fn from_u8(v: u8) -> Self {
        match v {
            1 => Self::Open,
            2 => Self::Tx,
            3 => Self::RxPacket,
            4 => Self::RxError,
            5 => Self::Reconfig,
            6 => Self::Close,
            other => Self::Unknown(other),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct IrTraceHeader {
    pub version: u8,
    pub snapshot_reason: SnapshotReason,
    pub diode_icon: u8,
    pub power_external: bool,
    pub battery_mv: u16,
    pub rail_mv: u16,
    pub fw_version: String,
    pub fw_build: String,
    pub snap_floating_blocks: u8,
    pub snap_direct_pulled: bool,
    pub snap_probe_dur: u16,
    pub snap_probe_flt: u16,
    pub snap_quiet_d: u16,
    pub snap_r_pd: i32,
    pub snap_r_bg: i32,
    pub snap_q_v_allow: i32,
    pub snap_noise_q999: i32,
    pub snap_byte_amplitude: i32,
    pub snap_epoch_cycle: u32,
    pub link_result: u8,
    pub link_phase: u8,
    pub link_last_command: u8,
    pub final_tx_pulse_ticks: u8,
    pub link_packets: u16,
    pub link_damaged: u16,
    pub session_reconfigures: u16,
    pub session_overflows: u16,
    pub session_framing_errors: u16,
    pub session_dropped_events: u16,
    pub session_duration_us: u32,
    pub event_count: u16,
    pub obs_count: u16,
    pub obs_first_index: u32,
    pub snap_trigger_cycle: u32,
    pub decoder_state_size: u16,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct IrTraceEvent {
    pub time_us: u32,
    pub kind: EventKind,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub v0: u32,
    pub v1: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct IrObservation {
    pub end_cycle: u32,
    pub duration: u16,
    pub flags: u8,
    pub sample_gap_cycles: u8,
    pub floating_blocks: u16,
    pub floating_cycles: u16,
}

/// What the raw fields mean. One trip: `duration` runs from release to crossing,
/// `floating_cycles` is the time floating before the pull-down switch (0: crossed
/// floating). Merged trips (flags bits 3-5 hold trips - 1, all crossed floating):
/// `duration` is the span from the first release, `floating_cycles` the released time.
impl IrObservation {
    pub fn trips(&self) -> u32 {
        u32::from((self.flags >> 3) & 7) + 1
    }

    /// One trip's time from release to crossing: a merged reading's mean.
    pub fn trip_cycles(&self) -> u32 {
        match self.trips() {
            1 => u32::from(self.duration),
            n => u32::from(self.floating_cycles) / n,
        }
    }

    /// The time floating before the pull-down switch; 0 if the trip crossed floating.
    pub fn pulled_after(&self) -> u32 {
        if self.trips() > 1 { 0 } else { u32::from(self.floating_cycles) }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct IrTrace {
    pub header: IrTraceHeader,
    pub events: Vec<IrTraceEvent>,
    pub observations: Vec<IrObservation>,
    pub decoder_state: Vec<u8>,
}

fn u16_le(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}
fn u32_le(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}
fn i32_le(b: &[u8], at: usize) -> i32 {
    i32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

impl IrTrace {
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        ensure!(
            bytes.len() >= HEADER_SIZE + 4,
            "IR trace is truncated ({} bytes).",
            bytes.len()
        );
        ensure!(&bytes[0..4] == MAGIC, "Not a Stickwalker IR trace.");
        let version = bytes[4];
        ensure!(
            version == 1 || version == VERSION,
            "Unsupported IR trace version {version}."
        );
        let event_count = usize::from(u16_le(bytes, 104));
        let obs_count = usize::from(u16_le(bytes, 106));
        let decoder_state_size = usize::from(u16_le(bytes, 116));
        ensure!(
            event_count <= MAX_EVENTS
                && obs_count <= MAX_OBS
                && decoder_state_size <= MAX_DECODER_STATE,
            "IR trace counts out of range (events={event_count}, obs={obs_count}, state={decoder_state_size})."
        );
        let expected_len =
            HEADER_SIZE + event_count * EVENT_SIZE + obs_count * OBS_SIZE + decoder_state_size + 4;
        ensure!(
            bytes.len() == expected_len,
            "IR trace length mismatch: got {}, expected {expected_len}.",
            bytes.len()
        );
        let crc_stored = u32_le(bytes, bytes.len() - 4);
        let crc_calc = crc32fast::hash(&bytes[..bytes.len() - 4]);
        if crc_stored != crc_calc {
            bail!("IR trace CRC mismatch (stored 0x{crc_stored:08x}, computed 0x{crc_calc:08x}).");
        }

        let fw_version = String::from_utf8_lossy(&bytes[12..28])
            .trim_end_matches('\0')
            .to_string();
        let fw_build = bytes[28..44]
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect();

        let header = IrTraceHeader {
            version,
            snapshot_reason: SnapshotReason::from_u8(bytes[5]),
            diode_icon: bytes[6],
            power_external: bytes[7] != 0,
            battery_mv: u16_le(bytes, 8),
            rail_mv: u16_le(bytes, 10),
            fw_version,
            fw_build,
            snap_floating_blocks: bytes[44],
            snap_direct_pulled: bytes[47] != 0,
            snap_probe_dur: u16_le(bytes, 48),
            snap_probe_flt: u16_le(bytes, 50),
            snap_quiet_d: if version == 1 { 0 } else { u16_le(bytes, 52) },
            snap_r_pd: i32_le(bytes, 56),
            snap_r_bg: i32_le(bytes, 60),
            snap_q_v_allow: i32_le(bytes, 64),
            snap_noise_q999: if version == 1 { 0 } else { i32_le(bytes, 68) },
            snap_byte_amplitude: if version == 1 { 0 } else { i32_le(bytes, 72) },
            snap_epoch_cycle: u32_le(bytes, 80),
            link_result: bytes[84],
            link_phase: bytes[85],
            link_last_command: bytes[86],
            final_tx_pulse_ticks: bytes[87],
            link_packets: u16_le(bytes, 88),
            link_damaged: u16_le(bytes, 90),
            session_reconfigures: u16_le(bytes, 92),
            session_overflows: u16_le(bytes, 94),
            session_framing_errors: u16_le(bytes, 96),
            session_dropped_events: u16_le(bytes, 98),
            session_duration_us: u32_le(bytes, 100),
            event_count: event_count as u16,
            obs_count: obs_count as u16,
            obs_first_index: u32_le(bytes, 108),
            snap_trigger_cycle: u32_le(bytes, 112),
            decoder_state_size: decoder_state_size as u16,
        };

        let mut events = Vec::with_capacity(event_count);
        let ev_base = HEADER_SIZE;
        for i in 0..event_count {
            let at = ev_base + i * EVENT_SIZE;
            events.push(IrTraceEvent {
                time_us: u32_le(bytes, at),
                kind: EventKind::from_u8(bytes[at + 4]),
                a: bytes[at + 5],
                b: bytes[at + 6],
                c: bytes[at + 7],
                v0: u32_le(bytes, at + 8),
                v1: u32_le(bytes, at + 12),
            });
        }

        let mut observations = Vec::with_capacity(obs_count);
        let obs_base = ev_base + event_count * EVENT_SIZE;
        for i in 0..obs_count {
            let at = obs_base + i * OBS_SIZE;
            observations.push(IrObservation {
                end_cycle: u32_le(bytes, at),
                duration: u16_le(bytes, at + 4),
                flags: bytes[at + 6],
                sample_gap_cycles: bytes[at + 7],
                floating_blocks: u16_le(bytes, at + 8),
                floating_cycles: u16_le(bytes, at + 10),
            });
        }

        let state_base = obs_base + obs_count * OBS_SIZE;
        let decoder_state = bytes[state_base..state_base + decoder_state_size].to_vec();

        Ok(Self {
            header,
            events,
            observations,
            decoder_state,
        })
    }
}

pub fn diagnose_ir(diagnostics: &Diagnostics) -> String {
    let link = diagnostics.link.as_ref();
    if let Some(ir) = diagnostics.ir.as_ref() {
        return diagnose_telemetry(ir, link);
    }
    match link {
        None => "No IR connection since the Stick last lost power.".to_string(),
        Some(l) if l.outcome == "Succeeded" => "Last connection succeeded.".to_string(),
        Some(l) if l.damaged > 0 => {
            "Signal reached the Stick but had damaged packets. Hold 3–5 cm apart and steady."
                .to_string()
        }
        Some(l) => format!("Last connection ended with: {}.", l.outcome),
    }
}

fn diagnose_telemetry(ir: &IrTelemetry, link: Option<&Link>) -> String {
    if ir.diode == "Reversed/5V fault" {
        return "Photodiode looks reversed or wired to 5 V. Check GPIO5 and GND orientation."
            .to_string();
    }
    if ir.diode == "Missing/short" {
        return "Photodiode looks disconnected or shorted to GND. Check the header pins."
            .to_string();
    }
    if ir.rail_mv > 0 && ir.rail_mv < 4650 {
        return format!(
            "Low 5 V IR emitter rail ({} mV). Try charging the Stick or using a different USB cable.",
            ir.rail_mv
        );
    }
    if ir.background_cycles > 0 && ir.background_cycles < 120 {
        return format!(
            "Very bright ambient light ({} cyc background). Move out of direct sun or shade the gap with your hand.",
            ir.background_cycles
        );
    }
    let allow_cyc = f32::from(ir.allowance_q8) / 256.0;
    if allow_cyc > 12.0 {
        return format!(
            "High electrical or LED-lighting noise ({allow_cyc:.1} cyc). Try unplugging the USB charger or moving away from dimmable LEDs or monitors."
        );
    }
    if ir.overflows > 0 {
        return "The IR receiver fell behind during the link, which happens with a very strong signal. Try again a little farther apart or at a slight angle."
            .to_string();
    }
    let succeeded = link.is_some_and(|l| l.outcome == "Succeeded");
    let had_errors = ir.framing_errors > 0 || link.is_some_and(|l| l.damaged > 0);
    if had_errors {
        if succeeded {
            return "IR link succeeded after recovering from noisy frames.".to_string();
        }
        return "Signal reached the Stick but dropped bits. Hold 3–5 cm apart and steady, away from bright lights."
            .to_string();
    }
    if link.is_some_and(|l| l.outcome == "No response") {
        return "Stick IR hardware looks healthy and quiet, but the DS or Pokéwalker didn’t reply. Check alignment, 3–5 cm distance, and Pokéwalker battery."
            .to_string();
    }
    if succeeded {
        return "IR hardware and link look healthy.".to_string();
    }
    "IR hardware looks ready.".to_string()
}

pub fn format_diagnostics(info: &Info) -> String {
    let Some(diagnostics) = &info.diagnostics else {
        return "This firmware keeps no diagnostics. Update the Stick to record them.".to_string();
    };
    let mut lines = Vec::new();
    lines.push(format!("IR health: {}", diagnose_ir(diagnostics)));
    lines.push(String::new());
    lines.push(match &diagnostics.link {
        None => "Last connection: none since power-on.".to_string(),
        Some(link) => format!(
            "Last connection: {} ({} packets received, {} damaged, last cmd 0x{:02X}).",
            link.outcome, link.packets, link.damaged, link.last_command
        ),
    });
    if let Some(ir) = &diagnostics.ir {
        lines.push(format!(
            "IR telemetry: diode {}, rail {} mV, window {} blk, bg {} cyc, noise {:.2} cyc, alpha {}, tx {} ticks, reconf {}, ovf {}, framing {}.",
            ir.diode,
            ir.rail_mv,
            ir.floating_blocks,
            ir.background_cycles,
            f32::from(ir.allowance_q8) / 256.0,
            ir.alpha_q8,
            ir.tx_pulse_ticks,
            ir.reconfigures,
            ir.overflows,
            ir.framing_errors
        ));
    }
    lines.push(String::new());
    if diagnostics.resets == 0 {
        lines.push("Unexpected restarts: none.".to_string());
    } else {
        lines.push(format!("Unexpected restarts: {}", diagnostics.resets));
        for reset in &diagnostics.recent {
            lines.push(format!(
                "  {} while {}, {} s after starting",
                reset.cause, reset.activity, reset.uptime_s
            ));
        }
    }
    let power = if info.power != 0 { "USB" } else { "Battery" };
    let build_short: String = info.build.chars().take(12).collect();
    lines.push(format!(
        "Device: Stickwalker {} ({}) · {} {} mV",
        info.version, build_short, power, info.millivolts
    ));
    lines.join("\n")
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::DeviceSettings;
    use crate::usb::DeviceMode;

    fn sample_trace_bytes() -> Vec<u8> {
        let state = [0x5au8; 32];
        let mut buf = vec![0u8; HEADER_SIZE + EVENT_SIZE * 2 + OBS_SIZE * 2 + state.len() + 4];
        buf[0..4].copy_from_slice(MAGIC);
        buf[4] = VERSION;
        buf[5] = 3; // Error
        buf[6] = 4; // Active
        buf[7] = 1; // USB
        buf[8..10].copy_from_slice(&4150u16.to_le_bytes());
        buf[10..12].copy_from_slice(&4980u16.to_le_bytes());
        buf[12..17].copy_from_slice(b"0.1.2");
        buf[28..44].copy_from_slice(&[0xab; 16]);
        buf[44] = 12;
        buf[45] = 2;
        buf[56..60].copy_from_slice(&145_000i32.to_le_bytes());
        buf[60..64].copy_from_slice(&12_000i32.to_le_bytes());
        buf[84] = 0; // Succeeded
        buf[86] = 0x0e;
        buf[87] = 104;
        buf[88..90].copy_from_slice(&30u16.to_le_bytes());
        buf[104..106].copy_from_slice(&2u16.to_le_bytes());
        buf[106..108].copy_from_slice(&2u16.to_le_bytes());
        buf[116..118].copy_from_slice(&(state.len() as u16).to_le_bytes());
        // Event 0: TX 0xFC width 130 len 1
        let e0 = HEADER_SIZE;
        buf[e0..e0 + 4].copy_from_slice(&1500u32.to_le_bytes());
        buf[e0 + 4] = 2;
        buf[e0 + 5] = 0xfc;
        buf[e0 + 6] = 130;
        buf[e0 + 7] = 1;
        // Event 1: RX_PACKET 0xFA len 1
        let e1 = HEADER_SIZE + EVENT_SIZE;
        buf[e1..e1 + 4].copy_from_slice(&1950u32.to_le_bytes());
        buf[e1 + 4] = 3;
        buf[e1 + 5] = 0xfa;
        buf[e1 + 6] = 1;
        // Obs 0
        let o0 = HEADER_SIZE + EVENT_SIZE * 2;
        buf[o0..o0 + 4].copy_from_slice(&100_000u32.to_le_bytes());
        buf[o0 + 4..o0 + 6].copy_from_slice(&520u16.to_le_bytes());
        buf[o0 + 7] = 2;
        buf[o0 + 8..o0 + 10].copy_from_slice(&12u16.to_le_bytes());
        let s0 = o0 + OBS_SIZE * 2;
        buf[s0..s0 + state.len()].copy_from_slice(&state);
        let crc = crc32fast::hash(&buf[..buf.len() - 4]);
        let end = buf.len() - 4;
        buf[end..].copy_from_slice(&crc.to_le_bytes());
        buf
    }

    #[test]
    fn parse_roundtrip_and_rejects_corruption() {
        let bytes = sample_trace_bytes();
        let parsed = IrTrace::parse(&bytes).expect("valid trace parses");
        assert_eq!(parsed.header.snapshot_reason, SnapshotReason::Error);
        assert_eq!(parsed.header.fw_version, "0.1.2");
        assert_eq!(parsed.header.snap_r_pd, 145_000);
        assert_eq!(parsed.header.final_tx_pulse_ticks, 104);
        assert_eq!(parsed.events.len(), 2);
        assert_eq!(parsed.events[0].kind, EventKind::Tx);
        assert_eq!(parsed.events[0].a, 0xfc);
        assert_eq!(parsed.events[0].b, 130);
        assert_eq!(parsed.observations.len(), 2);
        assert_eq!(parsed.observations[0].duration, 520);
        assert_eq!(parsed.observations[0].floating_blocks, 12);
        assert_eq!(parsed.header.decoder_state_size, 32);
        assert_eq!(parsed.decoder_state, vec![0x5a; 32]);

        let mut bad_crc = bytes.clone();
        bad_crc[10] ^= 0x01;
        assert!(IrTrace::parse(&bad_crc).is_err());

        let mut bad_magic = bytes.clone();
        bad_magic[0] = b'X';
        assert!(IrTrace::parse(&bad_magic).is_err());

        assert!(IrTrace::parse(&bytes[..bytes.len() - 1]).is_err());
    }

    #[test]
    fn diagnose_covers_real_hardware_faults() {
        let base_ir = IrTelemetry {
            diode: "Active",
            floating_blocks: 12,
            tx_pulse_ticks: 130,
            alpha_q8: 4,
            rail_mv: 5000,
            background_cycles: 480,
            allowance_q8: 4 * 256,
            reconfigures: 0,
            overflows: 0,
            framing_errors: 0,
        };
        let mk = |ir: IrTelemetry, link: Option<Link>| Diagnostics {
            resets: 0,
            recent: vec![],
            link,
            ir: Some(ir),
        };
        assert!(
            diagnose_ir(&mk(
                IrTelemetry {
                    diode: "Reversed/5V fault",
                    ..base_ir.clone()
                },
                None
            ))
            .contains("reversed")
        );
        assert!(
            diagnose_ir(&mk(
                IrTelemetry {
                    rail_mv: 4500,
                    ..base_ir.clone()
                },
                None
            ))
            .contains("4500 mV")
        );
        assert!(
            diagnose_ir(&mk(
                IrTelemetry {
                    background_cycles: 70,
                    ..base_ir.clone()
                },
                None
            ))
            .contains("bright ambient")
        );
        assert!(
            diagnose_ir(&mk(
                IrTelemetry {
                    allowance_q8: 16 * 256,
                    ..base_ir.clone()
                },
                None
            ))
            .contains("noise")
        );
        assert!(
            diagnose_ir(&mk(
                base_ir.clone(),
                Some(Link {
                    outcome: "No response",
                    packets: 0,
                    damaged: 0,
                    last_command: 0xfc
                })
            ))
            .contains("didn’t reply")
        );

        let info = Info {
            version: "0.1.2".into(),
            build: "abcdef1234567890".into(),
            mac: "aa:bb:cc:dd:ee:ff".into(),
            mode: DeviceMode::Ready,
            millivolts: 4100,
            settings: DeviceSettings::default(),
            power: 1,
            diagnostics: Some(mk(
                base_ir,
                Some(Link {
                    outcome: "Succeeded",
                    packets: 30,
                    damaged: 0,
                    last_command: 0x0e,
                }),
            )),
        };
        let report = format_diagnostics(&info);
        assert!(report.contains("IR health: IR hardware and link look healthy."));
        assert!(report.contains("Last connection: Succeeded"));
        assert!(report.contains("Stickwalker 0.1.2"));
    }
}
