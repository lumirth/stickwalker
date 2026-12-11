use crate::{
    DeviceSettings,
    protocol::{self, Session},
    save,
};
use anyhow::{Context, Result, ensure};
use serialport::SerialPortType;
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Port {
    pub path: String,
    pub serial: String,
}
pub(crate) fn mac_id(serial: &str) -> Option<String> {
    let mac = serial.replace([':', '-'], "");
    (mac.len() == 12 && mac.bytes().all(|b| b.is_ascii_hexdigit()))
        .then(|| mac.to_ascii_uppercase())
}
impl Port {
    pub(crate) fn same_device(&self, other: &Self) -> bool {
        match (mac_id(&self.serial), mac_id(&other.serial)) {
            (Some(a), Some(b)) => a == b,
            _ => self == other,
        }
    }
    pub fn label(&self, ports: &[Port]) -> String {
        self.label_with_mac(ports, None)
    }
    pub(crate) fn label_with_mac(&self, ports: &[Port], active: Option<(&Port, &str)>) -> String {
        let suffix = |port: &Port| {
            active
                .filter(|(selected, _)| selected == &port)
                .and_then(|(_, reported)| mac_id(reported))
                .or_else(|| mac_id(&port.serial))
                .map(|mac| mac[8..].to_owned())
        };
        let path = std::path::Path::new(&self.path)
            .file_name()
            .unwrap_or_default()
            .to_string_lossy();
        match suffix(self) {
            Some(id)
                if ports
                    .iter()
                    .any(|p| p != self && suffix(p).as_ref() == Some(&id)) =>
            {
                format!("Stick {id} ({path})")
            }
            Some(id) => format!("Stick {id}"),
            None => format!("Stick {path}"),
        }
    }
}
pub fn ports() -> Result<Vec<Port>> {
    let mut ports: Vec<_> = serialport::available_ports()?
        .into_iter()
        .filter_map(|p| match p.port_type {
            SerialPortType::UsbPort(u)
                if u.vid == 0x303a
                    && u.pid == 0x1001
                    && !(cfg!(target_os = "macos") && p.port_name.starts_with("/dev/tty.")) =>
            {
                Some(Port {
                    path: p.port_name,
                    serial: u.serial_number.unwrap_or_default(),
                })
            }
            _ => None,
        })
        .collect();
    ports.sort_by(|a, b| (&a.serial, &a.path).cmp(&(&b.serial, &b.path)));
    Ok(ports)
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DeviceMode {
    Ready,
    Linking,
    SaveFault,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Info {
    pub version: String,
    pub build: String,
    pub mac: String,
    pub mode: DeviceMode,
    pub millivolts: u16,
    pub settings: DeviceSettings,
    pub power: u8,
    /// Recent abnormal resets and the last connection, when the firmware keeps them.
    pub diagnostics: Option<Diagnostics>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Diagnostics {
    /// Abnormal resets since the record began, of which up to four are listed.
    pub resets: u8,
    pub recent: Vec<Reset>,
    pub link: Option<Link>,
    pub ir: Option<IrTelemetry>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct IrTelemetry {
    pub diode: &'static str,
    pub floating_blocks: u8,
    pub tx_pulse_ticks: u8,
    pub alpha_q8: u8,
    pub rail_mv: u16,
    pub background_cycles: u16,
    pub allowance_q8: u16,
    pub reconfigures: u16,
    pub overflows: u16,
    pub framing_errors: u16,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Reset {
    pub cause: &'static str,
    pub activity: &'static str,
    pub uptime_s: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Link {
    pub outcome: &'static str,
    pub packets: u16,
    pub damaged: u16,
    pub last_command: u8,
}

impl Diagnostics {
    fn parse(bytes: &[u8]) -> Option<Self> {
        if bytes.len() < 42 || bytes[0] != 1 {
            return None;
        }
        let resets = bytes[1];
        let recent = (0..usize::from(resets.min(4)))
            .map(|i| {
                let at = 2 + i * 8;
                Reset {
                    cause: match bytes[at] {
                        4 => "Crash",
                        5 => "Interrupt watchdog",
                        6 => "Task watchdog",
                        9 => "Brownout",
                        _ => "Watchdog",
                    },
                    activity: match bytes[at + 1] {
                        1 => "starting up",
                        2 => "playing",
                        3 => "connecting over IR",
                        4 => "saving",
                        5 => "transferring over USB",
                        6 => "asleep",
                        _ => "unknown activity",
                    },
                    uptime_s: u32::from_le_bytes(bytes[at + 4..at + 8].try_into().unwrap()),
                }
            })
            .collect();
        let link = bytes[34..42].iter().any(|b| *b != 0).then(|| Link {
            outcome: match bytes[34] {
                0 => "Succeeded",
                1 => "No response",
                2 => "Connection error",
                3 => "Rejected",
                4 => "No Pokémon",
                5 => "Already met this walker",
                6 => "Event already received",
                7 => "Event not received",
                _ => "Receive overflow",
            },
            packets: u16::from_le_bytes([bytes[38], bytes[39]]),
            damaged: u16::from_le_bytes([bytes[40], bytes[41]]),
            last_command: bytes[36],
        });
        let ir = (bytes.len() >= 58 && bytes[42..58].iter().any(|b| *b != 0)).then(|| IrTelemetry {
            diode: match bytes[42] {
                1 => "Missing/short",
                2 => "Reversed/5V fault",
                3 => "Ready",
                4 => "Active",
                _ => "Unknown",
            },
            floating_blocks: bytes[43],
            tx_pulse_ticks: bytes[44],
            alpha_q8: bytes[45],
            rail_mv: u16::from_le_bytes([bytes[46], bytes[47]]),
            background_cycles: u16::from_le_bytes([bytes[48], bytes[49]]),
            allowance_q8: u16::from_le_bytes([bytes[50], bytes[51]]),
            reconfigures: u16::from_le_bytes([bytes[52], bytes[53]]),
            overflows: u16::from_le_bytes([bytes[54], bytes[55]]),
            framing_errors: u16::from_le_bytes([bytes[56], bytes[57]]),
        });
        Some(Self { resets, recent, link, ir })
    }
}
impl Info {
    pub fn battery_percent(&self) -> u32 {
        let scale = [
            (3300, 0),
            (3600, 10),
            (3720, 30),
            (3820, 55),
            (3990, 80),
            (4200, 100),
        ];
        let mv = u32::from(self.millivolts);
        if mv >= 4200 {
            100
        } else {
            scale
                .windows(2)
                .find(|w| mv >= w[0].0 && mv < w[1].0)
                .map(|w| w[0].1 + (mv - w[0].0) * (w[1].1 - w[0].1) / (w[1].0 - w[0].0))
                .unwrap_or(0)
        }
    }

    pub fn read(session: &mut Session) -> Result<Self> {
        Self::parse(&session.request(protocol::STATUS, &[])?)
    }

    /// The status reply: a fixed 225-byte prefix (`ManagementStatus` in
    /// main/management.h), then fields newer firmware appends, which Desktop ignores.
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        let base = 74 + crate::settings::SETTINGS_SIZE;
        ensure!(
            bytes.len() >= base,
            "Couldn’t read the status of this Stick."
        );
        let mut remaining = bytes;
        let mut take = |size| {
            let (field, rest) = remaining.split_at(size);
            remaining = rest;
            field
        };
        let version = String::from_utf8_lossy(take(32))
            .trim_end_matches('\0')
            .to_string();
        let build = take(32).iter().map(|b| format!("{b:02x}")).collect();
        let mac = take(6)
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect::<Vec<_>>()
            .join(":");
        let mode = match take(1)[0] {
            0 => DeviceMode::Ready,
            1 => DeviceMode::Linking,
            2 => DeviceMode::SaveFault,
            _ => anyhow::bail!("Desktop doesn’t recognize the state of this Stick."),
        };
        let millivolts = u16::from_le_bytes(take(2).try_into().unwrap());
        let power = take(1)[0];
        let settings = DeviceSettings::from_bytes(take(crate::settings::SETTINGS_SIZE))?;
        let diagnostics = Diagnostics::parse(remaining);
        Ok(Self {
            version,
            build,
            mac,
            mode,
            millivolts,
            settings,
            power,
            diagnostics,
        })
    }
}

pub fn read_trace(session: &mut Session) -> Result<Option<Vec<u8>>> {
    let size_reply = session
        .request(protocol::TRACE, &[])
        .context("Couldn’t query IR trace from the Stick.")?;
    ensure!(
        size_reply.len() == 4,
        "The Stick returned an invalid IR trace size."
    );
    let total = u32::from_le_bytes(size_reply.try_into().unwrap()) as usize;
    if total == 0 {
        return Ok(None);
    }
    let max_size = crate::trace::HEADER_SIZE
        + crate::trace::MAX_EVENTS * crate::trace::EVENT_SIZE
        + crate::trace::MAX_OBS * crate::trace::OBS_SIZE
        + 4;
    ensure!(
        total <= max_size,
        "The Stick reported an oversized IR trace ({total} bytes)."
    );
    let mut bytes = Vec::with_capacity(total);
    while bytes.len() < total {
        let count = (total - bytes.len()).min(protocol::CHUNK);
        let mut request = (bytes.len() as u32).to_le_bytes().to_vec();
        request.extend((count as u16).to_le_bytes());
        let page = session
            .request(protocol::TRACE, &request)
            .context("Couldn’t read the IR trace. Try again.")?;
        ensure!(
            page.len() == count,
            "The Stick sent an incomplete IR trace. Try again."
        );
        bytes.extend(page);
    }
    crate::trace::IrTrace::parse(&bytes)?;
    Ok(Some(bytes))
}

pub fn read_eeprom(session: &mut Session) -> Result<Vec<u8>> {
    let mut bytes = Vec::with_capacity(save::EEPROM);
    while bytes.len() < save::EEPROM {
        let count = (save::EEPROM - bytes.len()).min(protocol::CHUNK);
        let mut request = (bytes.len() as u32).to_le_bytes().to_vec();
        request.extend((count as u16).to_le_bytes());
        let page = session
            .request(protocol::READ, &request)
            .context("Couldn’t export the save. Try again.")?;
        ensure!(
            page.len() == count,
            "The Stick sent an incomplete save. Try exporting again."
        );
        bytes.extend(page);
    }
    save::validate_eeprom(&bytes)?;
    Ok(bytes)
}

pub fn write_eeprom(session: &mut Session, image: &save::EepromImage) -> Result<()> {
    for (index, chunk) in image.bytes().chunks(protocol::CHUNK).enumerate() {
        let mut page = ((index * protocol::CHUNK) as u32).to_le_bytes().to_vec();
        page.extend(chunk);
        session.request(protocol::WRITE, &page)?;
    }
    Ok(())
}

pub fn reset_walker(session: &mut Session) -> Result<()> {
    session.request(protocol::WRITE, &[])?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Firmware and Desktop update independently.
    #[test]
    fn status_reads_the_fixed_prefix_and_ignores_appended_fields() {
        let settings = crate::settings::DeviceSettings::default().to_bytes();
        let mut reply = vec![0u8; 74];
        reply[..5].copy_from_slice(b"1.2.3");
        reply[64..70].copy_from_slice(&[1, 2, 3, 4, 5, 6]);
        reply[70] = 1;
        reply[71..73].copy_from_slice(&3900u16.to_le_bytes());
        reply[73] = 1;
        reply.extend(settings);
        assert_eq!(reply.len(), 225, "main/management.h: ManagementStatus is 225 bytes");
        let known = Info::parse(&reply).unwrap();
        assert_eq!((known.version.as_str(), known.mac.as_str(), known.millivolts), ("1.2.3", "01:02:03:04:05:06", 3900));
        assert_eq!(known.settings.to_bytes(), settings);
        let mut newer = reply.clone();
        newer.extend([0xa5; 300]);
        let extended = Info::parse(&newer).unwrap();
        assert_eq!((extended.version, extended.millivolts), (known.version, known.millivolts));
        assert!(Info::parse(&reply[..224]).is_err());
    }

    #[test]
    fn diagnostics_parses_legacy_and_extended_ir_telemetry() {
        let mut legacy = vec![0u8; 42];
        legacy[0] = 1;
        legacy[34] = 0; // Succeeded
        legacy[36] = 0x52;
        legacy[38..40].copy_from_slice(&12u16.to_le_bytes());
        legacy[40..42].copy_from_slice(&1u16.to_le_bytes());
        let parsed = Diagnostics::parse(&legacy).expect("legacy 42B record parses");
        assert_eq!(parsed.link.as_ref().unwrap().packets, 12);
        assert_eq!(parsed.link.as_ref().unwrap().damaged, 1);
        assert!(parsed.ir.is_none());

        let mut extended = legacy;
        extended.extend_from_slice(&[
            4,    // DIODE_ACTIVE
            12,   // floating_blocks
            130,  // tx_pulse_ticks
            18,   // alpha_q8
            0x24, 0x13, // rail_mv = 4900
            0x26, 0x02, // background_cycles = 550
            0x00, 0x05, // allowance_q8 = 1280
            0x01, 0x00, // reconfigures = 1
            0x00, 0x00, // overflows = 0
            0x02, 0x00, // framing_errors = 2
        ]);
        assert_eq!(extended.len(), 58);
        let parsed = Diagnostics::parse(&extended).expect("extended 58B record parses");
        let ir = parsed.ir.expect("extended IR telemetry present");
        assert_eq!(ir.diode, "Active");
        assert_eq!(ir.floating_blocks, 12);
        assert_eq!(ir.tx_pulse_ticks, 130);
        assert_eq!(ir.alpha_q8, 18);
        assert_eq!(ir.rail_mv, 4900);
        assert_eq!(ir.background_cycles, 550);
        assert_eq!(ir.allowance_q8, 1280);
        assert_eq!(ir.reconfigures, 1);
        assert_eq!(ir.overflows, 0);
        assert_eq!(ir.framing_errors, 2);
    }
}
