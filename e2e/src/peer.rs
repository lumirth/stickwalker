// The HGSS side of a Pokéwalker connection, written from the behavior of
// pokewalker_ir.c in the pokeheartgold decompilation: the 0xAA-framed packet
// layer, the passive handshake, and the 0x52 (send) and 0x40 (return) requests.
use std::io;

const TOKEN: u32 = 0x15ba_196b;
const RTC_SECONDS: u32 = 123_456_789;
const TIMEOUT_US: u64 = 100_000;
const COURSE: (u16, usize) = (0xd700, 10430);
const RECORDS: (u16, usize) = (0xd480, 548);
const ASSETS: (u16, usize) = (0x0280, 0x8ed0 - 0x0280);
const NOT_CONNECTED: i32 = 1;
const TIMED_OUT: i32 = 2;
const PROTOCOL: i32 = 12;
const DONE: i32 = 15;

#[derive(Clone, Copy, PartialEq)]
enum Request {
    Pair = 0x32,
    Send = 0x52,
    Return = 0x40,
    Gift = 0x60,
    ResetAll = 0x2a,
    RetailPeer = 0x10,
}

enum Transfer {
    Idle,
    // Pages written to the Walker; `pages` holds the wire payload of each.
    Write { step: u8, address: u16, pages: Vec<(u8, Vec<u8>)>, next: usize },
    // Bytes read from the Walker into `into`.
    Read { step: u8, address: u16, remaining: usize, into: Vec<u8> },
}

pub struct Peer {
    request: Request,
    identity: [u8; 104],
    walker: [u8; 104],
    records: Vec<u8>,
    course: Vec<u8>,
    assets: Vec<u8>,
    retail_eeprom: Vec<u8>,
    pub retail_responder: bool,
    pub retail_symmetric: bool,
    pub force_collision: bool,
    collision_injected: bool,
    pub slow_eeprom: bool,
    retail_rng: u32,
    retail_retries: u32,
    retail_phase: u8,
    retail_src: usize,
    retail_dst: usize,
    retail_rem: usize,
    next_probe_us: Option<u64>,
    retail_blocked_until_us: u64,
    reply_delay_us: u64,
    session: u32,
    handshake_started: bool,
    active: bool,
    closing: bool,
    last_receive: u64,
    now: u64,
    transfer: Transfer,
    error: i32,
    outbox: Vec<Vec<u8>>,
    pub result: i32,
    pub connected: bool,
}

impl Peer {
    pub fn open(mode: &str, eeprom: &[u8], course: Option<&[u8]>) -> io::Result<Self> {
        let request = match mode {
            "pair" => Request::Pair,
            "put" | "reject" => Request::Send,
            "back" => Request::Return,
            "gift" => Request::Gift,
            "reset-all" => Request::ResetAll,
            "retail-peer" => Request::RetailPeer,
            _ => return Err(io::Error::other(format!("Unknown HGSS request {mode}"))),
        };
        // The game's identity carries the trainer's pairing, language and version.
        let mut identity: [u8; 104] = eeprom[0xed..0xed + 104].try_into().unwrap();
        if mode == "reject" {
            // Deliberately mismatch trainer ID so HGSS issues IR_CMD_WALK_UPDATE_REJECTED (0x56).
            identity[0x0c] ^= 0xff;
        }
        if matches!(request, Request::Send | Request::Pair) {
            identity.copy_within(0..4, 4);
            identity.copy_within(8..10, 10);
        }
        if request != Request::RetailPeer {
            identity[0x60..0x64].copy_from_slice(&RTC_SECONDS.to_be_bytes());
        }
        let course = course.map(<[u8]>::to_vec).unwrap_or_default();
        if matches!(mode, "put" | "pair") && course.len() != COURSE.1 {
            return Err(io::Error::other("Sending/pairing needs the 10430-byte course"));
        }
        let assets = if request == Request::Pair {
            eeprom[ASSETS.0 as usize..ASSETS.0 as usize + ASSETS.1].to_vec()
        } else {
            Vec::new()
        };
        let retail_eeprom = if request == Request::RetailPeer {
            eeprom.to_vec()
        } else {
            Vec::new()
        };
        Ok(Self {
            request,
            identity,
            walker: [0; 104],
            records: eeprom[0xcc00..0xcc00 + RECORDS.1].to_vec(),
            course,
            assets,
            retail_eeprom,
            retail_responder: false,
            retail_symmetric: false,
            force_collision: false,
            collision_injected: false,
            slow_eeprom: false,
            retail_rng: 0x51a3_9c7d,
            retail_retries: 0,
            retail_phase: 0,
            retail_src: 0,
            retail_dst: 0,
            retail_rem: 0,
            next_probe_us: None,
            retail_blocked_until_us: 0,
            reply_delay_us: 380,
            session: TOKEN,
            handshake_started: false,
            active: false,
            closing: false,
            last_receive: 0,
            now: 0,
            transfer: Transfer::Idle,
            error: NOT_CONNECTED,
            outbox: Vec::new(),
            result: NOT_CONNECTED,
            connected: false,
        })
    }

    pub fn is_retail_walker(&self) -> bool {
        self.request == Request::RetailPeer
    }

    pub fn reply_delay_us(&self) -> u64 {
        self.reply_delay_us
    }

    pub fn receive(&mut self, at_us: u64, wire: &[u8]) -> io::Result<Vec<Vec<u8>>> {
        self.now = at_us;
        if !self.finished() {
            self.poll(wire);
        }
        Ok(self.flush())
    }

    pub fn advance(&mut self, at_us: u64) -> io::Result<Vec<Vec<u8>>> {
        if at_us < self.now {
            return Err(io::Error::other("Peer clock moved backwards"));
        }
        self.now = at_us;
        if self.request == Request::RetailPeer
            && !self.retail_responder
            && !self.finished()
            && !self.active
        {
            if self.retail_blocked_until_us > 0 {
                if at_us >= self.retail_blocked_until_us {
                    // Blocking H8 retryDelayTicks spin-wait ended: reset to probing and emit 0xFC.
                    self.retail_blocked_until_us = 0;
                    self.handshake_started = false;
                    self.outbox.push(vec![0xfc ^ 0xaa]);
                    self.next_probe_us = Some(at_us + 97_656);
                }
            } else if !self.handshake_started {
                let due = *self.next_probe_us.get_or_insert(at_us + 23_000);
                if at_us >= due {
                    if self.retail_symmetric && self.next_probe_us.is_some() && due > 23_000 {
                        // Real H8/38606R: after 97.656 ms inactivity, spin-wait blocking for
                        // (0..15) * 2.93 ms (total 97.7..141.6 ms) before emitting 0xFC.
                        self.retail_rng ^= self.retail_rng << 13;
                        self.retail_rng ^= self.retail_rng >> 17;
                        self.retail_rng ^= self.retail_rng << 5;
                        let jitter_us = u64::from(self.retail_rng & 15) * 2_930;
                        if jitter_us > 0 {
                            self.retail_blocked_until_us = at_us + jitter_us;
                        } else {
                            self.outbox.push(vec![0xfc ^ 0xaa]);
                            self.next_probe_us = Some(at_us + 97_656);
                        }
                    } else {
                        self.outbox.push(vec![0xfc ^ 0xaa]);
                        let step_us = if self.retail_symmetric { 97_656 } else { 50_000 };
                        self.next_probe_us = Some(at_us + step_us);
                    }
                }
            }
        }
        if !self.finished()
            && (self.active || self.handshake_started)
            && self.now - self.last_receive >= TIMEOUT_US
        {
            if self.request == Request::RetailPeer
                && !self.active
                && self.handshake_started
                && self.retail_retries < 20
            {
                // Real Pokewalker H8 returns from IR_PHASE_REPLY_SENT through blocking
                // retryDelayTicks spin-wait before emitting 0xFC (up to 20 retries).
                self.retail_retries += 1;
                self.handshake_started = false;
                if self.retail_symmetric {
                    self.retail_rng ^= self.retail_rng << 13;
                    self.retail_rng ^= self.retail_rng >> 17;
                    self.retail_rng ^= self.retail_rng << 5;
                    let jitter_us = u64::from(self.retail_rng & 15) * 2_930;
                    if jitter_us > 0 {
                        self.retail_blocked_until_us = at_us + jitter_us;
                    } else {
                        self.outbox.push(vec![0xfc ^ 0xaa]);
                        self.next_probe_us = Some(at_us + 97_656);
                    }
                }
            } else {
                self.close(true);
                self.fail(TIMED_OUT);
            }
        }
        Ok(self.flush())
    }

    // The game leaves the link screen once a request has an outcome.
    fn finished(&self) -> bool {
        !self.active && self.error != 0 && self.error != NOT_CONNECTED
    }

    fn flush(&mut self) -> Vec<Vec<u8>> {
        self.result = self.error;
        self.connected = self.active;
        std::mem::take(&mut self.outbox)
    }

    fn poll(&mut self, wire: &[u8]) {
        if self.request == Request::RetailPeer && self.now < self.retail_blocked_until_us {
            // H8/38606R is spinning in blocking retryDelayTicks before emitting IR_CONNECT.
            return;
        }
        let packet: Vec<u8> = wire.iter().map(|b| b ^ 0xaa).collect();
        match packet.len() {
            1 if self.active || packet[0] != 0xfc => return,
            2..=7 => return,
            0 => return,
            _ => {}
        }
        if packet.len() >= 8 {
            let mut zeroed = packet.clone();
            zeroed[2..4].fill(0);
            if u16::from_le_bytes([packet[2], packet[3]]) != checksum(&zeroed) {
                if self.active {
                    self.closing = true;
                }
                return;
            }
        }
        self.last_receive = self.now;
        let command = packet[0];
        let argument = packet.get(1).copied().unwrap_or(0);
        let session = if packet.len() >= 8 {
            u32::from_le_bytes(packet[4..8].try_into().unwrap())
        } else {
            0
        };
        if command < 0xf0 && (!self.active || session != self.session) {
            return;
        }
        if self.request == Request::RetailPeer {
            match command {
                0xfc if !self.active
                    && !self.handshake_started
                    && (self.retail_responder || self.retail_symmetric) =>
                {
                    self.handshake_started = true;
                    self.reply_delay_us = 450;
                    self.packet(&[], 0xfa, 2, TOKEN);
                }
                0xf8 if self.handshake_started && argument == 2 => {
                    self.session = session ^ TOKEN;
                    self.active = true;
                    self.closing = false;
                    self.handshake_started = false;
                    self.error = 0;
                    let status = self.identity;
                    self.reply_delay_us = 650;
                    self.send(&status, 0x10, 2);
                }
                0xfa if !self.active && argument == 2 => {
                    if self.force_collision && !self.collision_injected {
                        // Simulate both walkers having sent 0xFA concurrently: reply with a
                        // colliding 0xFA while the Stick is in IR_PHASE_REPLY_SENT, then
                        // back off so both sides must cleanly return to probing and retry.
                        self.collision_injected = true;
                        self.handshake_started = false;
                        self.reply_delay_us = 450;
                        self.packet(&[], 0xfa, 2, TOKEN);
                        self.retail_blocked_until_us = self.now + 35_160; // 12 * 2.93 ms blocking H8 backoff
                        self.next_probe_us = Some(self.now + 140_000);
                    } else {
                        self.session = session ^ TOKEN;
                        self.active = true;
                        self.closing = false;
                        self.handshake_started = false;
                        self.error = 0;
                        self.reply_delay_us = 450;
                        self.packet(&[], 0xf8, 2, TOKEN);
                    }
                }
                0xf6 => self.closing = true,
                0xf0.. => {}
                _ if !self.closing => self.on_retail_receive(command, argument, &packet[8..]),
                _ => {}
            }
            return;
        }
        match command {
            0xfc => {
                if self.handshake_started {
                    return;
                }
                self.handshake_started = true;
                if packet.len() > 1 && !self.active {
                    return;
                }
                self.packet(&[], 0xfa, 1, TOKEN);
                if self.active {
                    self.closing = true;
                }
            }
            0xf8 if self.handshake_started => {
                self.session = session ^ TOKEN;
                self.active = true;
                self.closing = false;
                self.handshake_started = false;
                self.connect(argument);
            }
            0xf6 => self.closing = true,
            0xf0.. => {}
            _ if !self.closing => self.on_receive(command, &packet[8..]),
            _ => {}
        }
    }

    fn retail_send_chunk(&mut self) {
        let chunk = self.retail_rem.min(128);
        let data = self.retail_eeprom[self.retail_src..self.retail_src + chunk].to_vec();
        let cmd = ((self.retail_dst & 0x80) as u8) | 0x02;
        let arg = (self.retail_dst >> 8) as u8;
        self.retail_src += chunk;
        self.retail_dst += chunk;
        self.retail_rem -= chunk;
        self.reply_delay_us = 550;
        self.send(&data, cmd, arg);
    }

    fn retail_request_chunk(&mut self) {
        let chunk = self.retail_rem.min(128) as u8;
        let req = [(self.retail_src >> 8) as u8, self.retail_src as u8, chunk];
        self.reply_delay_us = 550;
        self.send(&req, 0x0c, 2);
    }

    fn retail_build_info(&self) -> [u8; 56] {
        let mut info = [0u8; 56];
        info[0..4].copy_from_slice(&3500u32.to_be_bytes());
        info[4..6].copy_from_slice(&3000u16.to_be_bytes());
        info[8..12].copy_from_slice(&self.retail_eeprom[0x00ed..0x00ed + 4]);
        info[12..14].copy_from_slice(&self.retail_eeprom[0x00ed + 8..0x00ed + 10]);
        info[14..16].copy_from_slice(&self.retail_eeprom[0x8f00..0x8f02]);
        info[38..54].copy_from_slice(&self.retail_eeprom[0x00ed + 0x48..0x00ed + 0x58]);
        info
    }

    fn on_retail_receive(&mut self, command: u8, argument: u8, data: &[u8]) {
        match command {
            0x10 if data.len() >= 104 => {
                self.walker.copy_from_slice(&data[..104]);
                let status = self.identity;
                self.reply_delay_us = 650;
                self.send(&status, 0x12, 2);
            }
            0x12 if data.len() >= 104 => {
                self.walker.copy_from_slice(&data[..104]);
                self.retail_phase = 1;
                self.retail_src = 0x91be;
                self.retail_dst = 0xf400;
                self.retail_rem = 384;
                self.retail_send_chunk();
            }
            0x04 => {
                if self.retail_rem == 0 {
                    match self.retail_phase {
                        1 => {
                            self.retail_phase = 2;
                            self.retail_src = 0x993e;
                            self.retail_dst = 0xf580;
                            self.retail_rem = 320;
                            self.retail_send_chunk();
                        }
                        2 => {
                            self.retail_phase = 3;
                            self.retail_src = 0xcc00;
                            self.retail_dst = 0xdc00;
                            self.retail_rem = 548;
                            self.retail_send_chunk();
                        }
                        3 => {
                            self.retail_phase = 4;
                            self.retail_src = 0x91be;
                            self.retail_dst = 0xf400;
                            self.retail_rem = 384;
                            self.retail_request_chunk();
                        }
                        _ => {}
                    }
                } else {
                    self.retail_send_chunk();
                }
            }
            0x0e => {
                let n = data.len().min(self.retail_rem);
                self.retail_src += n;
                self.retail_dst += n;
                self.retail_rem -= n;
                if self.retail_rem == 0 {
                    match self.retail_phase {
                        4 => {
                            self.retail_phase = 5;
                            self.retail_src = 0x993e;
                            self.retail_dst = 0xf580;
                            self.retail_rem = 320;
                            self.retail_request_chunk();
                        }
                        5 => {
                            self.retail_phase = 6;
                            self.retail_src = 0xcc00;
                            self.retail_dst = 0xdc00;
                            self.retail_rem = 548;
                            self.retail_request_chunk();
                        }
                        6 => {
                            self.retail_phase = 7;
                            let info = self.retail_build_info();
                            self.reply_delay_us = 650;
                            self.send(&info, 0x14, 2);
                        }
                        _ => {}
                    }
                } else {
                    self.retail_request_chunk();
                }
            }
            0x02 | 0x82 => {
                let addr = (usize::from(argument) << 8) | usize::from(command & 0x80);
                if addr + data.len() <= self.retail_eeprom.len() {
                    self.retail_eeprom[addr..addr + data.len()].copy_from_slice(data);
                }
                // Real M95512 EEPROM page-program turnaround on H8/38606R:
                // 1.1 ms typical up to 5.0 ms datasheet maximum across temperature/age.
                self.reply_delay_us = if self.slow_eeprom { 5000 } else { 1100 };
                self.send(&[], 0x04, argument);
            }
            0x0c if data.len() >= 3 => {
                let addr = usize::from(u16::from_be_bytes([data[0], data[1]]));
                let len = usize::from(data[2]);
                if addr + len <= self.retail_eeprom.len() {
                    let chunk = self.retail_eeprom[addr..addr + len].to_vec();
                    self.reply_delay_us = 550;
                    self.send(&chunk, 0x0e, 2);
                }
            }
            0x14 => {
                if self.retail_phase == 7 {
                    self.retail_phase = 8;
                    self.reply_delay_us = 450;
                    self.send(&[], 0x16, 2);
                } else {
                    let info = self.retail_build_info();
                    self.reply_delay_us = 650;
                    self.send(&info, 0x14, 2);
                }
            }
            0x16 => {
                if self.retail_phase == 8 {
                    self.fail_and_close(DONE);
                } else {
                    self.reply_delay_us = 450;
                    self.send(&[], 0x16, 2);
                    self.fail_and_close(DONE);
                }
            }
            0x1c => self.fail_and_close(DONE),
            _ => {}
        }
    }

    fn connect(&mut self, result: u8) {
        self.error = 0;
        if !(1..=2).contains(&result) {
            return self.fail_and_close(PROTOCOL);
        }
        self.send(&[], 0x20, 1);
    }

    fn on_receive(&mut self, command: u8, data: &[u8]) {
        match command {
            0x22 if data.len() >= 104 => {
                self.walker.copy_from_slice(&data[..104]);
                self.validate();
            }
            0x26 => match self.request {
                Request::Pair => self.send(&[], 0x38, 1),
                Request::Send => self.send(&[], 0x5a, 1),
                Request::Return => {
                    self.send(&[], 0x4e, 1);
                    self.fail_and_close(DONE);
                }
                Request::Gift => self.send(&[], 0x66, 1),
                Request::ResetAll | Request::RetailPeer => {}
            },
            0x28 => self.fail_and_close(3),
            0x2a if self.request == Request::ResetAll => {
                if data.len() == 40 && data == &self.walker[0x10..0x38] {
                    self.fail_and_close(DONE);
                } else {
                    self.fail_and_close(PROTOCOL);
                }
            }
            0x9c | 0x9e => self.fail_and_close(PROTOCOL),
            0x34 if self.request == Request::Pair => {
                let pages = compressed_pages(&self.assets);
                self.begin_write(0x3a, ASSETS.0, pages);
            }
            0x54 if self.request == Request::Send => {
                let pages = compressed_pages(&self.course);
                self.begin_write(0x3c, COURSE.0, pages);
            }
            0x42 if self.request == Request::Return => self.begin_read(0x46, 0x8f00, 42),
            0x62 if self.request == Request::Gift => self.begin_read(0x48, 0xce80, 0xd4c),
            0x36 | 0x44 | 0x64 => self.fail_and_close(14),
            0x38 | 0x5a | 0x5e | 0x68 => self.fail_and_close(DONE),
            0x04 => self.write_acknowledged(),
            0x0e => self.read_received(data),
            _ => {}
        }
    }

    fn validate(&mut self) {
        let (own, walker) = (&self.identity, &self.walker);
        let u16_at = |b: &[u8; 104], at: usize| u16::from_le_bytes([b[at], b[at + 1]]);
        let registered = walker[0x5b] & 1 != 0;
        let strolling = walker[0x5b] & 2 != 0;
        let same_trainer = walker[0x0c..0x10] == own[0x0c..0x10];
        let newer_walker = walker[0x5d] > own[0x5d];
        let failure = match self.request {
            Request::Pair => registered.then_some(5),
            Request::Send => (!registered).then_some(5)
                .or(strolling.then_some(7))
                .or((walker[0..4] != own[0..4]).then_some(8))
                .or((u16_at(walker, 8) >> 2 != u16_at(own, 8) >> 2).then_some(9))
                .or((!same_trainer).then_some(11))
                .or(newer_walker.then_some(10)),
            Request::Return | Request::Gift => (!registered).then_some(5)
                .or((!strolling).then_some(6))
                .or((!same_trainer).then_some(11))
                .or((walker[4..8] != own[4..8]).then_some(8))
                .or((u16_at(walker, 10) >> 2 != u16_at(own, 10) >> 2).then_some(9))
                .or(newer_walker.then_some(10)),
            Request::ResetAll => {
                self.send(&[], 0x2a, 1);
                return;
            }
            Request::RetailPeer => None,
        };
        let request = self.request as u8;
        match failure {
            Some(error) => {
                self.send(&[], request + 4, 1);
                self.fail_and_close(error);
            }
            None => {
                if self.request == Request::Pair {
                    self.identity[0x10..0x38].copy_from_slice(&self.walker[0x10..0x38]);
                }
                let identity = self.identity;
                self.send(&identity, request, 1);
            }
        }
    }

    fn begin_write(&mut self, step: u8, address: u16, pages: Vec<(u8, Vec<u8>)>) {
        self.transfer = Transfer::Write { step, address, pages, next: 0 };
        self.write_next();
    }

    fn write_next(&mut self) {
        let Transfer::Write { address, pages, next, .. } = &mut self.transfer else { return };
        let (command, payload) = pages[*next].clone();
        let page = *address + (*next as u16) * 0x80;
        *next += 1;
        self.send(&payload, command | (page & 0x80) as u8, (page >> 8) as u8);
    }

    fn write_acknowledged(&mut self) {
        let Transfer::Write { step, pages, next, .. } = &self.transfer else { return };
        if *next < pages.len() {
            return self.write_next();
        }
        match step {
            0x3a => {
                let pages = compressed_pages(&self.course);
                self.begin_write(0x3c, COURSE.0, pages);
            }
            0x3c => {
                // The Walker keeps the game's clock with the trainer records.
                self.records[8..0x30].copy_from_slice(&self.walker[0x10..0x38]);
                let pages = raw_pages(&self.records);
                self.begin_write(0x3e, RECORDS.0, pages);
            }
            0x3e => {
                if self.request == Request::Pair {
                    self.send(&[], 0x24, 1);
                } else {
                    self.begin_read(0x48, 0xce80, 0xd4c);
                }
            }
            _ => self.fail_and_close(PROTOCOL),
        }
    }

    fn begin_read(&mut self, step: u8, address: u16, size: usize) {
        self.transfer = Transfer::Read { step, address, remaining: size, into: Vec::new() };
        self.read_next();
    }

    fn read_next(&mut self) {
        let Transfer::Read { address, remaining, .. } = &self.transfer else { return };
        let count = (*remaining).min(0x80) as u8;
        let [high, low] = address.to_be_bytes();
        self.send(&[high, low, count], 0x0c, 2);
    }

    fn read_received(&mut self, data: &[u8]) {
        let Transfer::Read { step, address, remaining, into } = &mut self.transfer else { return };
        let count = data.len().min(*remaining);
        into.extend_from_slice(&data[..count]);
        *address = address.wrapping_add(count as u16);
        *remaining -= count;
        if *remaining > 0 {
            return self.read_next();
        }
        match (*step, self.request) {
            (0x46, _) => self.begin_read(0x48, 0xce80, 0xd4c),
            (0x48, _) => self.begin_read(0x4a, 0xb800, 1736),
            (0x4a, Request::Send) => self.send(&[], 0x24, 1),
            (0x4a, Request::Return | Request::Gift) => self.begin_read(0x4c, 0xde24, 5480),
            (0x4c, _) => self.send(&[], 0x24, 1),
            _ => self.fail_and_close(PROTOCOL),
        }
    }

    fn fail(&mut self, error: i32) {
        if self.error == 0 {
            self.error = error;
        }
    }

    fn fail_and_close(&mut self, error: i32) {
        self.fail(error);
        self.close(false);
    }

    fn close(&mut self, timed_out: bool) {
        if self.active && !timed_out && self.request != Request::RetailPeer {
            self.packet(&[], 0xf4, 1, self.session);
        }
        self.active = false;
        self.closing = false;
        self.handshake_started = false;
        self.transfer = Transfer::Idle;
    }

    fn send(&mut self, payload: &[u8], command: u8, arg: u8) {
        if self.active {
            self.packet(payload, command, arg, self.session);
        }
    }

    fn packet(&mut self, payload: &[u8], command: u8, arg: u8, session: u32) {
        let mut packet = vec![command, arg, 0, 0];
        packet.extend_from_slice(&session.to_le_bytes());
        packet.extend_from_slice(payload);
        let sum = checksum(&packet);
        packet[2..4].copy_from_slice(&sum.to_le_bytes());
        self.outbox.push(packet.iter().map(|b| b ^ 0xaa).collect());
    }
}

fn checksum(bytes: &[u8]) -> u16 {
    let mut sum = 2u32;
    for (index, &byte) in bytes.iter().enumerate() {
        sum += if index & 1 == 0 { u32::from(byte) << 8 } else { u32::from(byte) };
    }
    sum = (sum >> 16) + (sum & 0xffff);
    sum += sum >> 16;
    sum as u16
}

// Raw writes send each 128-byte page, with a short final page.
fn raw_pages(data: &[u8]) -> Vec<(u8, Vec<u8>)> {
    data.chunks(0x80).map(|page| (0x02, page.to_vec())).collect()
}

// Compressed writes send each full page as LZ10 when that is smaller. The
// final partial page is stored as a padded 128-byte page.
fn compressed_pages(data: &[u8]) -> Vec<(u8, Vec<u8>)> {
    data.chunks(0x80)
        .map(|page| {
            if page.len() < 0x80 {
                let mut padded = page.to_vec();
                padded.resize(0x80, 0);
                return (0x02, padded);
            }
            match lz10(page) {
                Some(packed) => (0x00, packed),
                None => (0x02, page.to_vec()),
            }
        })
        .collect()
}

fn lz10(source: &[u8]) -> Option<Vec<u8>> {
    let mut out = vec![0x10, source.len() as u8, (source.len() >> 8) as u8, 0];
    let mut position = 0;
    while position < source.len() {
        let flags_at = out.len();
        out.push(0);
        for bit in 0..8 {
            if position >= source.len() {
                break;
            }
            let (length, distance) = (1..=position.min(0x1000))
                .map(|distance| {
                    let length = (0..18)
                        .take_while(|&k| {
                            position + k < source.len()
                                && source[position + k] == source[position + k - distance]
                        })
                        .count();
                    (length, distance)
                })
                .max_by_key(|&(length, distance)| (length, std::cmp::Reverse(distance)))
                .unwrap_or((0, 0));
            if length >= 3 {
                out[flags_at] |= 0x80 >> bit;
                out.push((((length - 3) << 4) | ((distance - 1) >> 8)) as u8);
                out.push((distance - 1) as u8);
                position += length;
            } else {
                out.push(source[position]);
                position += 1;
            }
        }
    }
    (out.len() < source.len()).then_some(out)
}

pub fn hex(bytes: &[u8]) -> String {
    use std::fmt::Write;
    let mut text = String::with_capacity(bytes.len() * 2);
    for byte in bytes {
        let _ = write!(text, "{byte:02x}");
    }
    text
}

#[cfg(test)]
mod tests {
    use super::*;

    fn unlz10(packed: &[u8]) -> Vec<u8> {
        let size = usize::from(packed[1]) | usize::from(packed[2]) << 8;
        let (mut out, mut at) = (Vec::new(), 4);
        while out.len() < size {
            let flags = packed[at];
            at += 1;
            for bit in 0..8 {
                if out.len() >= size {
                    break;
                }
                if flags & (0x80 >> bit) == 0 {
                    out.push(packed[at]);
                    at += 1;
                } else {
                    let length = usize::from(packed[at] >> 4) + 3;
                    let distance = (usize::from(packed[at] & 15) << 8 | usize::from(packed[at + 1])) + 1;
                    at += 2;
                    for _ in 0..length {
                        out.push(out[out.len() - distance]);
                    }
                }
            }
        }
        out
    }

    #[test]
    fn compressed_pages_decode_to_the_course() {
        let course: Vec<u8> = (0..COURSE.1).map(|i| ((i / 7) % 13) as u8 ^ (i as u8 & 0x40)).collect();
        let pages = compressed_pages(&course);
        assert!(pages.iter().any(|(command, _)| *command == 0));
        let decoded: Vec<u8> = pages
            .iter()
            .flat_map(|(command, page)| if *command == 0 { unlz10(page) } else { page.clone() })
            .collect();
        assert_eq!(&decoded[..COURSE.1], &course[..]);
        assert!(decoded[COURSE.1..].iter().all(|&b| b == 0));
    }
}
