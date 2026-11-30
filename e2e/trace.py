#!/usr/bin/env python3
"""Pull, inspect, and offline-replay Stickwalker .swtrace IR diagnostic traces."""
from __future__ import annotations

import argparse
import glob
import os
import statistics
import struct
import subprocess
import sys
import tempfile
import termios
import time
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

MAGIC = b"SWTR"
VERSION = 1
HEADER_FMT = "<4sBBBBHH16s16sBBBBHHHHiiiiiIIBBBBHHHHHHIHHIIHHII"
HEADER_SIZE = struct.calcsize(HEADER_FMT)
EVENT_FMT = "<IBBBBII"
EVENT_SIZE = struct.calcsize(EVENT_FMT)
OBS_FMT = "<IHBBHH"
OBS_SIZE = struct.calcsize(OBS_FMT)

assert HEADER_SIZE == 128, HEADER_SIZE
assert EVENT_SIZE == 16, EVENT_SIZE
assert OBS_SIZE == 12, OBS_SIZE

SNAP_NAMES = {0: "none", 1: "quiet", 2: "rx", 3: "error"}
DIODE_NAMES = {0: "Hidden", 1: "Missing/short", 2: "Reversed/5V fault", 3: "Ready", 4: "Active"}
LINK_OUTCOMES = {
    0: "Succeeded",
    1: "No response",
    2: "Connection error",
    3: "Rejected",
    4: "No Pokemon",
    5: "Already met",
    6: "Event already received",
    7: "Event not received",
    8: "Receive overflow",
    255: "Not reported",
}
EVENT_NAMES = {1: "OPEN", 2: "TX", 3: "RX_PKT", 4: "RX_ERR", 5: "RECONF", 6: "CLOSE"}

SLIP_END = 0xC0
SLIP_ESC = 0xDB
MANAGE_STATUS = 1
MANAGE_TRACE = 7
CHUNK = 4080


def parse_trace(raw: bytes) -> dict:
    if len(raw) < HEADER_SIZE + 4:
        raise ValueError(f"Trace too short ({len(raw)} bytes)")
    fields = struct.unpack_from(HEADER_FMT, raw, 0)
    (
        magic,
        ver,
        snap_reason,
        diode_icon,
        power_ext,
        bat_mv,
        rail_mv,
        fw_ver,
        fw_build,
        s_fb,
        s_mg,
        s_cf,
        s_dp,
        s_pdur,
        s_pflt,
        s_cdref,
        s_ndref,
        s_rpd,
        s_rbg,
        s_qv,
        s_ri,
        s_rig,
        s_fmin,
        s_epoch,
        l_res,
        l_phase,
        l_cmd,
        f_tx,
        l_pkts,
        l_dmg,
        s_reconf,
        s_ovf,
        s_fe,
        s_drop,
        s_dur,
        ev_n,
        obs_n,
        obs_first,
        snap_trig,
        dec_state_sz,
        ring_peak,
        decode_cycles,
        decoded_obs,
    ) = fields
    if magic != MAGIC:
        raise ValueError(f"Bad trace magic: {magic!r}")
    if ver != VERSION:
        raise ValueError(f"Unsupported trace version: {ver}")
    expected = HEADER_SIZE + ev_n * EVENT_SIZE + obs_n * OBS_SIZE + dec_state_sz + 4
    if len(raw) != expected:
        raise ValueError(f"Length mismatch: got {len(raw)}, expected {expected}")
    crc_stored = struct.unpack_from("<I", raw, len(raw) - 4)[0]
    crc_calc = zlib.crc32(raw[:-4]) & 0xFFFFFFFF
    if crc_stored != crc_calc:
        raise ValueError(f"CRC mismatch: stored=0x{crc_stored:08x} calc=0x{crc_calc:08x}")

    header = {
        "version": ver,
        "snapshot_reason": snap_reason,
        "diode_icon": diode_icon,
        "power_external": bool(power_ext),
        "battery_mv": bat_mv,
        "rail_mv": rail_mv,
        "fw_version": fw_ver.split(b"\x00", 1)[0].decode("utf-8", errors="replace"),
        "fw_build": fw_build.hex(),
        "snap_floating_blocks": s_fb,
        "snap_min_gap": s_mg,
        "snap_cal_floating": bool(s_cf),
        "snap_direct_pulled": bool(s_dp),
        "snap_probe_dur": s_pdur,
        "snap_probe_flt": s_pflt,
        "snap_cal_d_ref": s_cdref,
        "snap_noise_d_ref": s_ndref,
        "snap_r_pd": s_rpd,
        "snap_r_bg": s_rbg,
        "snap_q_v_allow": s_qv,
        "snap_r_i_allow": s_ri,
        "snap_r_i_guard": s_rig,
        "snap_floating_minimum": s_fmin,
        "snap_epoch_cycle": s_epoch,
        "link_result": l_res,
        "link_phase": l_phase,
        "link_last_command": l_cmd,
        "final_tx_pulse_ticks": f_tx,
        "link_packets": l_pkts,
        "link_damaged": l_dmg,
        "session_reconfigures": s_reconf,
        "session_overflows": s_ovf,
        "session_framing_errors": s_fe,
        "session_dropped_events": s_drop,
        "session_duration_us": s_dur,
        "event_count": ev_n,
        "obs_count": obs_n,
        "obs_first_index": obs_first,
        "snap_trigger_cycle": snap_trig,
        "decoder_state_size": dec_state_sz,
        "ring_peak": ring_peak,
        "decode_cycles": decode_cycles,
        "decoded_observations": decoded_obs,
    }

    events = []
    pos = HEADER_SIZE
    for _ in range(ev_n):
        t_us, kind, a, b, c, v0, v1 = struct.unpack_from(EVENT_FMT, raw, pos)
        pos += EVENT_SIZE
        events.append({"time_us": t_us, "kind": kind, "a": a, "b": b, "c": c, "v0": v0, "v1": v1})

    observations = []
    for _ in range(obs_n):
        end_c, dur, flg, gap, flt_blk, flt_c = struct.unpack_from(OBS_FMT, raw, pos)
        pos += OBS_SIZE
        observations.append({
            "end_cycle": end_c,
            "duration": dur,
            "flags": flg,
            "sample_gap_cycles": gap,
            "floating_blocks": flt_blk,
            "floating_cycles": flt_c,
        })

    decoder_state = raw[pos : pos + dec_state_sz]
    return {
        "header": header,
        "events": events,
        "observations": observations,
        "decoder_state": decoder_state,
    }


def unpack_first5(first: int, v0: int, length: int) -> str:
    bs = [first, v0 & 0xFF, (v0 >> 8) & 0xFF, (v0 >> 16) & 0xFF, (v0 >> 24) & 0xFF]
    n = min(length, 5)
    hex_str = " ".join(f"{b:02x}" for b in bs[:n])
    return hex_str + (" ..." if length > 5 else "")


def format_err_flags(flags: int) -> str:
    parts = []
    if flags & 1:
        parts.append("FRAMING")
    if flags & 2:
        parts.append("OVERRUN")
    if flags & 4:
        parts.append("GAP")
    if flags & 8:
        parts.append("CHECKSUM")
    return "|".join(parts) if parts else f"0x{flags:02x}"


def inspect_trace(trace: dict) -> None:
    h = trace["header"]
    power = "USB" if h["power_external"] else "Battery"
    print(f"=== Stickwalker IR Trace (v{h['version']}) ===")
    print(f"Firmware:  {h['fw_version']} ({h['fw_build'][:12]}…)  Power: {power} {h['battery_mv']} mV  5V rail: {h['rail_mv']} mV")
    print(f"Diode:     {DIODE_NAMES.get(h['diode_icon'], h['diode_icon'])}  Duration: {h['session_duration_us'] / 1000.0:.2f} ms")
    print(
        f"Outcome:   {LINK_OUTCOMES.get(h['link_result'], h['link_result'])} "
        f"(phase={h['link_phase']}, last_cmd=0x{h['link_last_command']:02x}, "
        f"packets={h['link_packets']}, damaged={h['link_damaged']})"
    )
    print(
        f"Counters:  final_tx={h['final_tx_pulse_ticks']} ticks ({h['final_tx_pulse_ticks'] / 80.0:.2f} us), "
        f"reconf={h['session_reconfigures']}, ovf={h['session_overflows']}, "
        f"framing={h['session_framing_errors']}, dropped_ev={h['session_dropped_events']}"
    )
    if h["decoded_observations"]:
        print(
            f"Headroom:  ring peak {h['ring_peak']}/8192 ({h['ring_peak'] / 81.92:.0f}%), "
            f"decoder {h['decode_cycles'] / h['decoded_observations']:.0f} cycles/observation "
            f"over {h['decoded_observations']} observations"
        )
    print(
        f"Snapshot:  reason={SNAP_NAMES.get(h['snapshot_reason'], h['snapshot_reason'])}, "
        f"obs={h['obs_count']} (first_idx={h['obs_first_index']}, trig_cyc={h['snap_trigger_cycle']}, "
        f"state={h['decoder_state_size']}B)"
    )
    print(
        f"Decoder:   fb={h['snap_floating_blocks']} direct={int(h['snap_direct_pulled'])} "
        f"cal_flt={int(h['snap_cal_floating'])} min_gap={h['snap_min_gap']} "
        f"probe={h['snap_probe_dur']}/{h['snap_probe_flt']} d_ref={h['snap_cal_d_ref']}/{h['snap_noise_d_ref']}"
    )
    print(
        f"           r_pd={h['snap_r_pd']} r_bg={h['snap_r_bg']} "
        f"q_v={h['snap_q_v_allow']} r_i={h['snap_r_i_allow']} r_i_guard={h['snap_r_i_guard']} "
        f"flt_min={h['snap_floating_minimum']}"
    )

    events = trace["events"]
    if events:
        print(f"\n--- Session Timeline ({len(events)} events) ---")
        last_tx_us = None
        for ev in events:
            t_ms = ev["time_us"] / 1000.0
            k = ev["kind"]
            name = EVENT_NAMES.get(k, f"EVT_{k}")
            if k == 1:  # OPEN
                print(
                    f"  {t_ms:9.3f} ms  {name:7s}  fb={ev['a']} min_gap={ev['b']} "
                    f"d_ref~{ev['c'] * 8} r_bg={struct.unpack('<i', struct.pack('<I', ev['v0']))[0]} "
                    f"q_v={struct.unpack('<i', struct.pack('<I', ev['v1']))[0]}"
                )
            elif k == 2:  # TX
                last_tx_us = ev["time_us"]
                print(
                    f"  {t_ms:9.3f} ms  {name:7s}  len={ev['c']:3d} w={ev['b']:3d} ({ev['b']/80.0:.2f}us) "
                    f"dur={ev['v1']}us  [{unpack_first5(ev['a'], ev['v0'], ev['c'])}]"
                )
            elif k == 3:  # RX_PKT
                turn = f" (+{ev['time_us'] - last_tx_us}us)" if last_tx_us is not None else ""
                print(
                    f"  {t_ms:9.3f} ms  {name:7s}  len={ev['b']:3d} err={ev['c']} "
                    f"peak={struct.unpack('<i', struct.pack('<I', ev['v1']))[0]}{turn}  "
                    f"[{unpack_first5(ev['a'], ev['v0'], ev['b'])}]"
                )
            elif k == 4:  # RX_ERR
                print(
                    f"  {t_ms:9.3f} ms  {name:7s}  {format_err_flags(ev['a'])} after={ev['b']}B "
                    f"fb={ev['c']} r_bg={struct.unpack('<i', struct.pack('<I', ev['v0']))[0]} "
                    f"q_v={struct.unpack('<i', struct.pack('<I', ev['v1']))[0]}"
                )
            elif k == 5:  # RECONF
                print(
                    f"  {t_ms:9.3f} ms  {name:7s}  fb {ev['b']} -> {ev['a']} "
                    f"r_bg={struct.unpack('<i', struct.pack('<I', ev['v0']))[0]} "
                    f"q_v={struct.unpack('<i', struct.pack('<I', ev['v1']))[0]}"
                )
            elif k == 6:  # CLOSE
                print(
                    f"  {t_ms:9.3f} ms  {name:7s}  diode={DIODE_NAMES.get(ev['a'], ev['a'])} "
                    f"tx={ev['b']} fe={ev['c']}"
                )
            else:
                print(f"  {t_ms:9.3f} ms  {name:7s}  a={ev['a']} b={ev['b']} c={ev['c']} v0={ev['v0']} v1={ev['v1']}")

    obs = trace["observations"]
    if obs:
        durs = [o["duration"] for o in obs if o["flags"] == 0]
        gaps = [o["sample_gap_cycles"] for o in obs]
        flts = [o["floating_cycles"] for o in obs if o["floating_cycles"] > 0]
        if durs:
            d_sorted = sorted(durs)
            med = d_sorted[len(d_sorted) // 2]
            p05 = d_sorted[max(0, len(d_sorted) * 5 // 100)]
            p95 = d_sorted[min(len(d_sorted) - 1, len(d_sorted) * 95 // 100)]
            span_ms = ((obs[-1]["end_cycle"] - obs[0]["end_cycle"]) & 0xFFFFFFFF) / 240_000.0
            print(f"\n--- Raw GPIO5 Waveform ({len(obs)} obs, {span_ms:.2f} ms) ---")
            print(
                f"  duration (cyc): min={d_sorted[0]} p05={p05} med={med} p95={p95} max={d_sorted[-1]} "
                f"(dip={med - d_sorted[0]} cyc)"
            )
            print(
                f"  sample_gap max={max(gaps)} cyc  "
                f"crossed_while_floating={sum(1 for o in obs if o['floating_cycles'] == 0)}/{len(obs)}  "
                f"flt_spread={(max(flts) - min(flts)) if flts else 0} cyc"
            )


def replay_trace(trace_path: Path, export_raw: Path | None) -> int:
    raw = trace_path.read_bytes()
    trace = parse_trace(raw)
    if export_raw is not None:
        h = trace["header"]
        pos = HEADER_SIZE + h["event_count"] * EVENT_SIZE
        export_raw.write_bytes(raw[pos : pos + h["obs_count"] * OBS_SIZE])
        print(f"Exported {h['obs_count']} raw InfraredObservation records to {export_raw}")
    if not trace["observations"]:
        print("Trace contains 0 raw GPIO5 observations; nothing to replay.")
        return 0

    local_fw_build = ""
    fw_bin = ROOT / "build/firmware/stickwalker.bin"
    if fw_bin.is_file():
        fw_bytes = fw_bin.read_bytes()
        if len(fw_bytes) >= 0xC0 and struct.unpack_from("<I", fw_bytes, 0x20)[0] == 0xABCD5432:
            local_fw_build = fw_bytes[0xB0:0xC0].hex()
    trace_fw_build = trace["header"]["fw_build"]
    allow_exact_state = 1
    if trace["header"]["decoder_state_size"] > 0 and local_fw_build and trace_fw_build != local_fw_build:
        print(
            f"Warning: trace fw_build={trace_fw_build[:12]}… != local build={local_fw_build[:12]}…; "
            f"skipping raw decoder_state to avoid struct-layout mismatch",
            file=sys.stderr,
        )
        allow_exact_state = 0

    with tempfile.TemporaryDirectory(prefix="swtrace-replay-") as td:
        td_path = Path(td)
        harness = td_path / "replay_swtrace.c"
        harness.write_text(r'''
#include "infrared_decoder.h"
#include "infrared_trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("fopen"); return 2; }
    IrTraceHeader h;
    if (fread(&h, sizeof(h), 1, f) != 1) return 2;
    if (memcmp(h.magic, "SWTR", 4) != 0 || h.version != IR_TRACE_VERSION) return 2;
    if (fseek(f, (long)h.event_count * (long)sizeof(IrTraceEvent), SEEK_CUR) != 0) return 2;
    InfraredObservation *obs = calloc(h.obs_count ? h.obs_count : 1u, sizeof(*obs));
    if (!obs) return 2;
    if (h.obs_count && fread(obs, sizeof(*obs), h.obs_count, f) != h.obs_count) return 2;

    InfraredDecoder dec;
    bool loaded_exact = false;
    bool allow_exact = (argc >= 3 && strcmp(argv[2], "1") == 0);
    if (allow_exact && h.decoder_state_size == sizeof(dec)) {
        if (fread(&dec, 1u, sizeof(dec), f) != sizeof(dec)) return 2;
        loaded_exact = true;
    } else if (h.decoder_state_size > 0u && h.decoder_state_size != sizeof(dec)) {
        fprintf(stderr, "Warning: trace decoder_state_size=%u != sizeof(InfraredDecoder)=%zu; using header fallback\n",
                (unsigned)h.decoder_state_size, sizeof(dec));
    }
    fclose(f);

    if (!loaded_exact) {
        infrared_decoder_init(&dec);
        dec.direct_pulled = h.snap_direct_pulled != 0;
        dec.min_gap = h.snap_min_gap ? h.snap_min_gap : 2u;
        dec.probe_dur = h.snap_probe_dur;
        dec.probe_flt = h.snap_probe_flt;
        dec.r_pd = h.snap_r_pd;
        dec.r_bg = h.snap_r_bg;
        dec.q_v_allow = h.snap_q_v_allow;
        dec.r_i_allow = h.snap_r_i_allow;
        dec.r_i_guard = h.snap_r_i_guard;
        dec.cal_d_ref = h.snap_cal_d_ref;
        dec.noise_d_ref = h.snap_noise_d_ref;
        dec.noise_d_inv_q16 = h.snap_noise_d_ref
            ? ((1u << 16) + (uint32_t)h.snap_noise_d_ref / 2u) / (uint32_t)h.snap_noise_d_ref
            : 0u;
        dec.cal_floating = h.snap_cal_floating != 0;
        dec.floating_minimum = h.snap_floating_minimum;
        dec.background_ready = h.snap_r_pd > 0;
        infrared_decoder_rearm(&dec);
    }

    unsigned at = 0, decoded = 0, errors = 0;
    uint16_t cur_fb = h.snap_floating_blocks;
    printf("--- Offline Decoder Replay (%u observations, %s state) ---\n",
           h.obs_count, loaded_exact ? "exact checkpoint" : "header fallback");
    while (at < h.obs_count) {
        /* Feed up to the next in-band floating_blocks change or RECONFIGURE flag,
         * matching infrared_esp32.c's live receive loop. */
        unsigned run = 1u;
        while (at + run < h.obs_count &&
               obs[at + run].floating_blocks == obs[at].floating_blocks &&
               (obs[at + run].flags & INFRARED_OBSERVATION_RECONFIGURE) == 0u) {
            run++;
        }
        InfraredDecodedByte out;
        unsigned consumed = 0;
        bool got = infrared_decoder_consume(&dec, obs + at, run, &consumed, &out);
        if (consumed > 0u) {
            for (unsigned i = 0u; i < consumed; ++i) {
                uint16_t fb = obs[at + i].floating_blocks;
                if ((obs[at + i].flags & INFRARED_OBSERVATION_RECONFIGURE) != 0u || fb != cur_fb) {
                    cur_fb = fb;
                    infrared_decoder_set_window(&dec, cur_fb);
                }
            }
        }
        if (got) {
            uint32_t dt_us = (out.completed_cycle - obs[0].end_cycle) / 240u;
            if (out.errors) {
                errors++;
                printf("  +%6u us  ERR=0x%02x  at_obs=%u  r_bg=%d q_v=%d\n",
                       dt_us, out.errors, at + consumed, dec.r_bg,
                       dec.q_v_rearm > dec.q_v_allow ? dec.q_v_rearm : dec.q_v_allow);
            } else {
                decoded++;
                printf("  +%6u us  BYTE=0x%02x (wire 0x%02x)  peak=%d  at_obs=%u\n",
                       dt_us, out.value, out.value ^ 0xaa, dec.byte_peak_depth, at + consumed);
            }
        }
        if (consumed == 0 && !got) break;
        at += consumed;
    }
    printf("Replay summary: %u bytes decoded, %u errors (final r_bg=%d q_v=%d r_i=%d)\n",
           decoded, errors, dec.r_bg,
           dec.q_v_rearm > dec.q_v_allow ? dec.q_v_rearm : dec.q_v_allow, dec.r_i_allow);
    free(obs);
    return 0;
}
''')
        exe = td_path / "replay_swtrace"
        subprocess.run(
            [
                "cc",
                "-std=c11",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(ROOT / "main/infrared"),
                "-I",
                str(ROOT / "pokewalker/include"),
                str(harness),
                str(ROOT / "main/infrared/infrared_decoder.c"),
                str(ROOT / "main/infrared/ir_physics.c"),
                str(ROOT / "main/infrared/ir_framer.c"),
                "-o",
                str(exe),
            ],
            check=True,
        )
        p = subprocess.run([str(exe), str(trace_path), str(allow_exact_state)], check=False)
        return p.returncode


def slip_frame(op: int, seq: int, payload: bytes) -> bytes:
    raw = b"SW\x01" + struct.pack("<BHH", op, seq, len(payload)) + payload
    raw += struct.pack("<I", zlib.crc32(raw) & 0xFFFFFFFF)
    out = bytearray([SLIP_END])
    for b in raw:
        if b == SLIP_END:
            out.extend([SLIP_ESC, 0xDC])
        elif b == SLIP_ESC:
            out.extend([SLIP_ESC, 0xDD])
        else:
            out.append(b)
    out.append(SLIP_END)
    return bytes(out)


def find_serial_port(explicit: str | None) -> str:
    if explicit:
        return explicit
    try:
        import serial.tools.list_ports  # type: ignore

        for p in serial.tools.list_ports.comports():
            if p.vid == 0x303A and p.pid == 0x1001:
                if sys.platform == "darwin" and p.device.startswith("/dev/tty."):
                    continue
                return p.device
    except ImportError:
        pass
    patterns = ["/dev/cu.usbmodem*"] if sys.platform == "darwin" else ["/dev/ttyACM*"]
    matches = sorted(p for pat in patterns for p in glob.glob(pat))
    if not matches:
        raise RuntimeError("No Stickwalker USB serial port found. Pass --port <device>.")
    return matches[0]


class PosixSerial:
    def __init__(self, path: str):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = 0
        attrs[1] = 0
        attrs[2] = (attrs[2] & ~(termios.PARENB | termios.CSTOPB | termios.CSIZE)) | termios.CS8 | termios.CLOCAL | termios.CREAD
        attrs[3] = 0
        attrs[4] = termios.B115200
        attrs[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)

    def write(self, data: bytes) -> None:
        view = memoryview(data)
        while view:
            try:
                n = os.write(self.fd, view)
                view = view[n:]
            except BlockingIOError:
                time.sleep(0.002)

    def read_some(self) -> bytes:
        try:
            return os.read(self.fd, 4096)
        except BlockingIOError:
            time.sleep(0.005)
            return b""

    def close(self) -> None:
        os.close(self.fd)


def usb_request(ser: PosixSerial, op: int, seq: int, payload: bytes, timeout: float = 2.0) -> bytes:
    ser.write(slip_frame(op, seq, payload))
    buf = bytearray()
    esc = False
    discard = False
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        chunk = ser.read_some()
        for b in chunk:
            if b == SLIP_END:
                raw = bytes(buf)
                buf.clear()
                ok = (
                    not discard
                    and not esc
                    and len(raw) >= 13
                    and raw[:3] == b"SW\x01"
                    and len(raw) == 12 + struct.unpack_from("<H", raw, 6)[0]
                    and (zlib.crc32(raw[:-4]) & 0xFFFFFFFF) == struct.unpack_from("<I", raw, len(raw) - 4)[0]
                )
                esc = False
                discard = False
                if ok and raw[3] == op and struct.unpack_from("<H", raw, 4)[0] == seq:
                    status = raw[8]
                    if status != 0:
                        names = {1: "BUSY (linking?)", 2: "UNSUPPORTED/INVALID", 3: "FAILED"}
                        raise RuntimeError(f"Stick returned status {status} ({names.get(status, 'unknown')})")
                    return raw[9:-4]
            elif not discard:
                if esc:
                    esc = False
                    if b == 0xDC:
                        buf.append(SLIP_END)
                    elif b == 0xDD:
                        buf.append(SLIP_ESC)
                    else:
                        discard = True
                elif b == SLIP_ESC:
                    esc = True
                else:
                    buf.append(b)
    raise TimeoutError(f"Timed out waiting for management op {op}")


def pull_trace(port_arg: str | None, out_path: Path, run_replay: bool) -> int:
    port = find_serial_port(port_arg)
    print(f"Connecting to {port}…")
    ser = PosixSerial(port)
    try:
        size_bytes = usb_request(ser, MANAGE_TRACE, 1, b"")
        total = struct.unpack("<I", size_bytes)[0]
        if total == 0:
            print("No IR trace recorded on this Stick yet. Run Connect first, then pull again.")
            return 1
        data = bytearray()
        seq = 2
        while len(data) < total:
            n = min(CHUNK, total - len(data))
            req = struct.pack("<IH", len(data), n)
            page = usb_request(ser, MANAGE_TRACE, seq, req)
            seq = (seq + 1) & 0xFFFF
            if len(page) != n:
                raise RuntimeError(f"Short read at offset {len(data)}: got {len(page)}, expected {n}")
            data.extend(page)
    finally:
        ser.close()

    trace = parse_trace(bytes(data))
    out_path.write_bytes(data)
    print(f"Saved {len(data)} bytes to {out_path}\n")
    inspect_trace(trace)
    if run_replay and trace["observations"]:
        print()
        return replay_trace(out_path, None)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_pull = sub.add_parser("pull", help="Pull latest .swtrace over USB from a connected Stick")
    p_pull.add_argument("output", nargs="?", default="stickwalker-trace.swtrace", type=Path)
    p_pull.add_argument("--port", help="Serial device path (auto-detected if omitted)")
    p_pull.add_argument("--replay", action="store_true", help="Also run offline decoder replay")

    p_ins = sub.add_parser("inspect", help="Inspect header, timeline, and raw GPIO5 stats of a .swtrace file")
    p_ins.add_argument("trace", type=Path)

    p_rep = sub.add_parser("replay", help="Replay a .swtrace waveform through production infrared_decoder.c")
    p_rep.add_argument("trace", type=Path)
    p_rep.add_argument("--export-raw", type=Path, help="Optional output path for raw InfraredObservation records")

    args = parser.parse_args()
    if args.cmd == "pull":
        return pull_trace(args.port, args.output, args.replay)
    if args.cmd == "inspect":
        inspect_trace(parse_trace(args.trace.read_bytes()))
        return 0
    if args.cmd == "replay":
        return replay_trace(args.trace, args.export_raw)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
