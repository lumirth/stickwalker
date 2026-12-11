#!/usr/bin/env python3
"""Run the StickS3 firmware with local retail EEPROMs and the simulated HGSS game."""

import argparse
from concurrent.futures import FIRST_COMPLETED, ThreadPoolExecutor, wait
from fnmatch import fnmatch
import os
from pathlib import Path
import re
import subprocess
import sys
import time
from tempfile import TemporaryDirectory
from fixtures import expedition

ROOT = Path(__file__).resolve().parents[1]
from storage_reader import decode

STATUS = 0xED
COURSE = slice(0x8F00, 0x8F00 + 10430)
PAIRING = slice(STATUS + 12, STATUS + 56)


def default_jobs() -> int:
    if sys.platform == "darwin":
        try:
            proc = subprocess.run(["sysctl", "-n", "hw.perflevel0.physicalcpu"],
                                  check=True, capture_output=True, text=True)
            return int(proc.stdout.strip())
        except (OSError, ValueError, subprocess.CalledProcessError):
            pass
    return os.cpu_count() or 1


def invoke(command, label: str, **kwargs) -> subprocess.CompletedProcess:
    try:
        done = subprocess.run(command, check=True, capture_output=True, text=True, **kwargs)
        # A pass says nothing of how near CPU0 came to overflowing the ring.
        for line in done.stdout.splitlines():
            if "IR ring peak" in line:
                print(f"  {label}: {line.strip()}", flush=True)
        return done
    except subprocess.CalledProcessError as error:
        lines = []
        for stream, text in (("stderr", error.stderr), ("stdout", error.stdout)):
            if text and text.strip():
                lines.extend(f"{stream}: {line}" for line in text.strip().splitlines()[-8:])
        detail = " | ".join(lines) or "no output"
        raise RuntimeError(f"{label} exited with status {error.returncode}: {detail}") from error


def flags(eeprom: bytes) -> int:
    return eeprom[STATUS + 91] & 3


def steps(eeprom: bytes) -> int:
    return int.from_bytes(eeprom[0x156:0x15A], "big")


def run(args, output: Path) -> None:
    if not args.skip_prechecks:
        invoke([sys.executable, ROOT / "pokewalker/port/check_upstream.py"], "check_upstream.py")
    # Verify esp32sim revision/patch and build stickwalker-e2e once up front to avoid
    # per-journey git/cargo lock contention across parallel worker threads.
    invoke([ROOT / "e2e/run", "--build-only"], "e2e build", cwd=ROOT)
    e2e_bin = ROOT / "e2e/target/release/stickwalker-e2e"

    ready = args.empty.read_bytes()
    retail = args.course.read_bytes()
    if len(ready) != 65536 or len(retail) != 65536 or flags(ready) != 1 or flags(retail) != 3:
        raise ValueError("Use a registered empty walker and an active retail course")

    def boot(name, journey, seed, *, trace=None, carry=False, **options):
        directory = output / name
        directory.mkdir(exist_ok=True)
        command = [e2e_bin, args.rom, args.firmware, seed, journey, directory]
        if trace:
            command.append(trace)
        environment = {key: value for key, value in os.environ.items()
                       if not key.startswith("STICK_") or key in ("STICK_OBS_LOG", "STICK_PULSE_LOG", "STICK_PRICE_CPU0")}
        if carry:
            options["STICK_KEEP_FLASH"] = "1"
        invoke(command, f"{name} simulator", cwd=ROOT,
               env=environment | {"STICK_TIMING": args.timing} | options)
        if carry:
            partition = (directory / "flash.bin").read_bytes()[0x610000:]
        else:
            partition = (directory / "walker2.bin").read_bytes()
            (directory / "walker2.bin").unlink()
        image, runtime = decode(partition)
        if journey in ("first-boot", "send", "return", "pair", "gameplay", "inventory") and not any(key in options for key in (
                "STICK_TEAR_COMMIT", "STICK_UNPLUG_ON_SEND", "STICK_DROP_PULSE_IN_REPLY")):
            assert image == (directory / "live-eeprom.bin").read_bytes()
        return image, runtime

    def send(name, seed=args.empty, *, carry=False, **options):
        return boot(name, "send", seed, carry=carry, STICK_COURSE_EEPROM=str(args.course),
                    STICK_PEER_EEPROM=str(args.empty), **options)

    def sent_course(eeprom):
        assert flags(eeprom) == 3 and eeprom[COURSE] == retail[COURSE]
        assert eeprom[PAIRING] == ready[PAIRING]

    def paired_course(eeprom):
        assert flags(eeprom) == 3 and eeprom[COURSE] == retail[COURSE]
        assert eeprom[STATUS + 12:STATUS + 16] == ready[STATUS + 12:STATUS + 16]
        assert eeprom[STATUS + 16:STATUS + 56] == eeprom[0x83:0xAB] == eeprom[0x183:0x1AB]
        assert eeprom[0x83:0xAB][-6:] == bytes.fromhex('020500000001')

    def previous_save(eeprom):
        assert flags(eeprom) == 1 and eeprom[COURSE] == ready[COURSE]
        assert eeprom[PAIRING] == ready[PAIRING]

    erased = output / "empty.eeprom"
    erased.write_bytes(b"\xff" * 65536)
    sent_flash = output / "send/flash.bin"
    results = {}

    def first_boot():
        fresh, _ = boot("first-boot", "first-boot", erased)
        assert fresh[:8] == b"nintendo" and flags(fresh) == 0
        identity = fresh[0x83:0xAB]
        assert not identity.startswith(b"StickS3"), "EEPROM deviceId must be binary, not an ASCII banner"
        assert identity[-6:] == bytes.fromhex('020500000001')
        assert identity == fresh[0x183:0x1AB] == fresh[STATUS + 16:STATUS + 56]
        return identity

    def second_identity():
        other, _ = boot("second-identity", "first-boot", erased, STICK_MAC="02:05:00:00:00:02")
        assert other[0x83:0xAB] == other[0x183:0x1AB] == other[STATUS + 16:STATUS + 56]
        return other[0x83:0xAB]

    def imported_identity():
        imported, _ = boot("imported-identity", "first-boot", args.empty, STICK_MAC="02:05:00:00:00:02")
        assert imported[0x83:0xAB] == ready[0x83:0xAB]
        assert imported[0x183:0x1AB] == ready[0x183:0x1AB]
        assert imported[PAIRING] == ready[PAIRING]

    def run_clock():
        directory = output / "clock"
        directory.mkdir(exist_ok=True)
        invoke([e2e_bin, args.rom, args.firmware, args.empty, "clock", directory],
               "clock simulator", cwd=ROOT)

    def run_send_root():
        sent, clock = send("send", carry=True, STICK_IR_PATH="weak-low-trip", STICK_POWER="expansion",
                           STICK_VERIFY_TRACE="1")
        sent_course(sent)
        trace_file = output / "send/ir.swtrace"
        assert trace_file.is_file(), "Missing ir.swtrace from send journey"
        invoke([sys.executable, ROOT / "e2e/trace.py", "inspect", trace_file],
               "send trace inspection", cwd=ROOT)
        rep = invoke([sys.executable, ROOT / "e2e/trace.py", "replay", trace_file],
                     "send trace replay", cwd=ROOT)
        assert "exact checkpoint state" in rep.stdout, f"Trace did not replay from exact checkpoint: {rep.stdout}"
        assert "0 errors" in rep.stdout, f"Unexpected trace replay output: {rep.stdout}"
        return sent, clock

    def faulted(name, fault):
        def journey():
            recovered, _ = send(name, carry=name == "cut-during-publication", **fault)
            previous_save(recovered)
            if name == "corrupted-send":
                err_trace = output / name / "error.swtrace"
                assert err_trace.is_file(), "Missing error.swtrace from corrupted-send"
                rep = invoke([sys.executable, ROOT / "e2e/trace.py", "replay", err_trace],
                             f"{name} error trace replay", cwd=ROOT)
                assert "exact checkpoint state" in rep.stdout, f"Error trace did not use exact checkpoint: {rep.stdout}"
                # The offline replay from the pre-error checkpoint must match the live
                # RX_PKT event and reproduce the link failure.
                import trace as swtrace
                parsed_err = swtrace.parse_trace(err_trace.read_bytes())
                rx_pkts = [e for e in parsed_err["events"] if e["kind"] == 3]
                assert rx_pkts, f"Expected live RX_PKT event in error.swtrace: {parsed_err['events']}"
                live_pkt = rx_pkts[-1]
                replayed_bytes = [
                    int(line.split("BYTE=0x", 1)[1][:2], 16)
                    for line in rep.stdout.splitlines()
                    if "BYTE=0x" in line
                ]
                has_err = "ERR=0x" in rep.stdout
                if not has_err:
                    live_len = live_pkt["b"]
                    live_file = output / name / "live_damaged_pkt.bin"
                    assert live_file.is_file(), "Missing live_damaged_pkt.bin from corrupted-send"
                    live_bytes = list(live_file.read_bytes())
                    assert len(live_bytes) == live_len
                    assert 0 < len(replayed_bytes) <= live_len, (
                        f"Offline replay byte count {len(replayed_bytes)} out of range for live RX_PKT len {live_len}: {rep.stdout}"
                    )
                    # Every byte decoded offline must match the same suffix of the live packet.
                    expected_suffix = live_bytes[live_len - len(replayed_bytes) :]
                    assert replayed_bytes == expected_suffix, (
                        f"Offline replay mismatch ({len(replayed_bytes)}/{live_len}B): "
                        f"got {replayed_bytes[:8]}..{replayed_bytes[-4:]} vs live {expected_suffix[:8]}..{expected_suffix[-4:]}"
                    )
                    if len(replayed_bytes) >= 8 and len(replayed_bytes) == live_len:
                        total = sum(
                            replayed_bytes[i] << (8 if (i & 1) == 0 else 0)
                            for i in range(len(replayed_bytes))
                            if i not in (2, 3)
                        )
                        while total >> 16:
                            total = (total & 0xFFFF) + (total >> 16)
                        expected_csum = ((total & 0xFF) << 8) | ((total >> 8) & 0xFF)
                        actual_csum = (replayed_bytes[2] << 8) | replayed_bytes[3]
                        assert actual_csum != expected_csum, (
                            f"Replayed corrupted packet unexpectedly passed checksum: {replayed_bytes}"
                        )
        return journey

    def checked_send(name, **options):
        def journey():
            sent_course(send(name, **options)[0])
        return journey

    def pocket_walk():
        sent, clock = results["send"]
        walked, walked_clock = boot("pocket-walk", "pocket-walk", sent_flash, carry=True)
        assert 150 <= steps(walked) - steps(sent) <= 230
        assert walked[COURSE] == sent[COURSE]
        assert int.from_bytes(walked_clock[:8], "little") > int.from_bytes(clock[:8], "little")
        print(f"Pocket walk credited {steps(walked) - steps(sent)} steps", flush=True)
        trainer = output / "trainer.eeprom"
        trainer.write_bytes(walked)
        returned, _ = boot("return", "return", output / "pocket-walk/flash.bin",
                           STICK_PEER_EEPROM=str(trainer), STICK_POWER="battery", STICK_IR_PATH="weak")
        assert flags(returned) == 1 and returned[PAIRING] == sent[PAIRING]
        reply = (output / "return/walker.txt").read_text().splitlines()
        rental = bytes(byte ^ 0xAA for byte in bytes.fromhex(reply[4]))
        assert rental[0] == 0x0E and rental[8:24] == retail[COURSE][:16]
        assert steps(returned) == steps(walked)

    def muted_input():
        sent, _ = results["send"]
        muted = bytearray(sent)
        for at in (0x156, 0x256):
            muted[at + 23] &= ~6
            muted[at + 24] = (1 + sum(muted[at:at + 24])) & 255
        muted_path = output / "muted.eeprom"
        muted_path.write_bytes(muted)
        boot("muted-input", "muted-input", muted_path)

    def plain(name):
        return lambda: boot(name, name, sent_flash)

    def depleted():
        sent, _ = results["send"]
        image, _ = boot("depleted", "depleted", sent_flash)
        assert image[PAIRING] == sent[PAIRING] and image[COURSE] == sent[COURSE]

    def recovered(name):
        def journey():
            sent, _ = results["send"]
            image, _ = boot(name, name, sent_flash)
            assert flags(image) == 3 and image[COURSE] == sent[COURSE]
            assert image[PAIRING] == sent[PAIRING] and steps(image) == steps(sent)
        return journey

    def gameplay():
        sent, _ = results["send"]
        # Start from a saved expedition with earned history; the separate pocket
        # journey exercises the sensor path. Keep the retail course's nonzero gates.
        gameplay_seed = output / "gameplay-seed.bin"
        threshold = int.from_bytes(sent[0x8f00 + 130:0x8f00 + 132], "little")
        assert threshold > 0
        expedition(sent_flash, gameplay_seed, daily=threshold + 1500, hourly=2000,
                   random_state=0x12345678)
        played, _ = boot("gameplay", "gameplay", gameplay_seed, carry=True)
        rebooted, _ = boot("inventory-reboot", "inventory", output / "gameplay/flash.bin", carry=True)
        assert played[0xce8c:0xcecc] == rebooted[0xce8c:0xcecc]
        trainer = output / "gameplay-trainer.eeprom"
        trainer.write_bytes(played)
        finished, _ = boot("expedition-return", "return", output / "gameplay/flash.bin",
                           STICK_PEER_EEPROM=str(trainer))
        assert flags(finished) == 1 and finished[PAIRING] == sent[PAIRING]

    def peers(name="peers", *, same_seed=False, compact=True, **extra):
        # Only the base story idles through the result timeout and a full minute
        # before midnight; the optical variants start 30 s from midnight.
        clock = {} if not compact else {"clock_seconds": 86400 - 30}
        def journey():
            sent, _ = results["send"]
            first, second = output / f"{name}-a.bin", output / f"{name}-b.bin"
            peer_identity = bytearray(sent[0x83:0xab])
            peer_identity[-1] ^= 1
            expedition(sent_flash, first, daily=4500, hourly=4000, random_state=0x12345678, midnight=True, **clock)
            expedition(sent_flash, second, daily=3500, hourly=3000,
                       random_state=0x12345678 if same_seed else 0x71654321,
                       identity=peer_identity, midnight=True, **clock)
            environment = {key: value for key, value in os.environ.items()
                           if not key.startswith("STICK_") or key in ("STICK_OBS_LOG", "STICK_PULSE_LOG", "STICK_PRICE_CPU0")}
            compact_env = {"STICK_PEER_COMPACT": "1"} if compact else {}
            invoke([e2e_bin, args.rom, args.firmware, first, "walkers", output / name, second],
                   f"{name} simulator", cwd=ROOT,
                   env=environment | {"STICK_TIMING": args.timing} | compact_env | extra)
        return journey

    def retail_peer(name="retail-peer", *, path="weak", **extra):
        def journey():
            peer_a = output / f"{name}-a.bin"
            expedition(sent_flash, peer_a, daily=4500, hourly=4000, random_state=0x12345678, midnight=False)
            retail_eep = bytearray(retail)
            for off in (0x83, 0x183, STATUS + 16, STATUS + 0x100 + 16, 0xCC00 + 8):
                retail_eep[off + 39] ^= 0x55
            # Keep each mirrored record's checksum (1 + byte sum, after the
            # record) valid, as the walker's own EepromMirrorWrite would.
            for base, length in ((0x83, 40), (0x183, 40), (STATUS, 104), (STATUS + 0x100, 104)):
                retail_eep[base + length] = (1 + sum(retail_eep[base:base + length])) & 0xff
            retail_path = output / f"{name}.eeprom"
            retail_path.write_bytes(retail_eep)
            # Peer clocks stay inside IrDA's +-0.87% (8,700 ppm), the bit-rate
            # tolerance the requirements page holds the receiver to.
            opts = dict(STICK_PEER_EEPROM=str(retail_path),
                        STICK_IR_PATH=path, STICK_CLOCK_SKEW_PPM="8700", STICK_SELF_ECHO="1",
                        STICK_CACHE_TIMING="1", STICK_SEED="1")
            opts.update(extra)
            boot(name, "retail-peer", peer_a, **opts)
        return journey

    def gift_and_reset():
        sent, _ = results["send"]
        trainer = output / "gift-trainer.eeprom"
        trainer.write_bytes(sent)
        gifted, _ = boot("gift", "gift", sent_flash, STICK_PEER_EEPROM=str(trainer),
                         STICK_IR_PATH="weak", STICK_SEED="1")
        assert flags(gifted) == 3 and gifted[PAIRING] == sent[PAIRING]
        wiped, _ = boot("reset-all", "reset-all", sent_flash, STICK_PEER_EEPROM=str(trainer),
                        STICK_IR_PATH="nominal", STICK_SEED="1")
        assert flags(wiped) == 0

    def run_pair_trace():
        before, trace, prediction = args.pair
        paired, _ = boot("pair", "pair", before, trace=trace)
        expected = prediction.read_bytes()
        assert flags(paired) & 1
        assert paired[0x280:0x8ED0] == expected[0x280:0x8ED0]
        assert paired[COURSE] == expected[0xD700:0xD700 + 10430]
        assert paired[0xCC00:0xCC00 + 548] == expected[0xD480:0xD480 + 548]

    def stop_invariance():
        """A send's core states, stopped every millisecond and every 40 us, agree at every
        millisecond: where the host stops the emulator must not change the run."""
        states = []
        for label, stride in (("coarse", "1000"), ("fine", "40")):
            dump = output / f"stop-invariance-{label}.txt"
            dump.unlink(missing_ok=True)
            send(f"stop-invariance-{label}", SIM_STOP_US=stride, SIM_STOP_DUMP=str(dump),
                 STICK_IR_PATH="weak", STICK_SEED="1")
            states.append({int(line.split()[0]): line for line in dump.read_text().splitlines()})
        common = sorted(states[0].keys() & states[1].keys())
        assert len(common) > 1000, f"only {len(common)} common stops"
        differ = [c for c in common if states[0][c] != states[1][c]]
        assert not differ, (
            f"core states depend on where the emulator stops, first at cycle {differ[0]}: "
            f"{states[0][differ[0]]} against {states[1][differ[0]]}. Devices must advance in rounds "
            "on the 1 us grid, with offsets from the cell's index (e2e/src/rig.rs, esp32s3.patch).")

    # name -> (priority, deps, callable): higher priority runs first, so the
    # longest jobs and the roots others wait on start early.
    tasks = {}

    def add(name, fn, *, deps=(), priority=50):
        tasks[name] = (priority, tuple(deps), fn)

    if not args.skip_prechecks:
        add("precheck-storage", lambda: invoke([sys.executable, ROOT / "e2e/storage.py"], "precheck-storage"), priority=95)
        add("precheck-infrared", lambda: invoke([sys.executable, ROOT / "e2e/infrared.py"], "precheck-infrared"), priority=90)

    # Critical-path roots that unlock downstream journeys.
    add("send", run_send_root, priority=100)
    add("cut-during-publication", faulted("cut-during-publication", {"STICK_TEAR_COMMIT": "publish"}), priority=98)

    add("pair-slow-pad-low-trip", lambda: paired_course(boot(
        "pair-slow-pad-low-trip", "pair", erased, STICK_PEER_EEPROM=str(args.empty),
        STICK_COURSE_EEPROM=str(args.course), STICK_IR_PATH="slow-pad-low-trip",
        STICK_POWER="battery", STICK_CLOCK_SKEW_PPM="-8700",
        STICK_SELF_ECHO="1", STICK_SEED="3")[0]), priority=75)
    add("pair-lamp-room", lambda: paired_course(boot(
        "pair-lamp-room", "pair", erased, STICK_PEER_EEPROM=str(args.empty),
        STICK_COURSE_EEPROM=str(args.course), STICK_IR_PATH="lamp-room",
        STICK_DS_VBLANK_JITTER="1", STICK_INTER_BYTE_GAP_US="30",
        STICK_SELF_ECHO="1", STICK_SEED="2")[0]), priority=74)
    add("pair-synthetic", lambda: paired_course(boot(
        "pair-synthetic", "pair", erased, STICK_PEER_EEPROM=str(args.empty),
        STICK_COURSE_EEPROM=str(args.course), STICK_IR_PATH="weak",
        STICK_SELF_ECHO="1", STICK_SEED="1")[0]), priority=73)
    add("ds-vblank-jitter", checked_send("ds-vblank-jitter", STICK_DS_VBLANK_JITTER="1", STICK_INTER_BYTE_GAP_US="25", STICK_IR_PATH="weak", STICK_SEED="1"), priority=68)
    add("lamp-room-send", checked_send("lamp-room-send", STICK_IR_PATH="lamp-room", STICK_DS_VBLANK_JITTER="1", STICK_INTER_BYTE_GAP_US="30", STICK_SEED="1"), priority=67)
    add("aim-delay-nominal-tx", checked_send("aim-delay-nominal-tx", STICK_AIM_DELAY_MS="550", STICK_EXPECT_NOMINAL_TX="1", STICK_IR_PATH="weak", STICK_SEED="1"), priority=66)
    add("hand-wobble", checked_send("hand-wobble", STICK_HAND_WOBBLE="1", STICK_CLOCK_SKEW_PPM="-8700", STICK_SEED="1"), priority=65)
    add("daylight-send", checked_send("daylight-send", STICK_IR_PATH="daylight", STICK_SEED="1"), priority=64)
    add("cache-timed-send", checked_send("cache-timed-send", STICK_CACHE_TIMING="1", STICK_IR_PATH="weak", STICK_SEED="1"), priority=63)
    add("aim-lamp-to-dark", checked_send("aim-lamp-to-dark", STICK_IR_PATH="slow-pad", STICK_STARTUP_AMBIENT_UA="35", STICK_SEED="1"), priority=62)
    add("slow-pad-daylight-to-dark", checked_send("slow-pad-daylight-to-dark", STICK_IR_PATH="slow-pad", STICK_STARTUP_AMBIENT_UA="150", STICK_SELF_ECHO="1", STICK_CACHE_TIMING="1", STICK_SEED="2"), priority=62)
    add("self-sat-fast-reply", checked_send("self-sat-fast-reply", STICK_IR_PATH="weak", STICK_SELF_ECHO="1", STICK_FAST_REPLY="1", STICK_SEED="1"), priority=61)
    add("saggy-usb-send", checked_send("saggy-usb-send", STICK_POWER="usb", STICK_USB_MV="4550", STICK_IR_PATH="weak", STICK_SEED="1"), priority=60)
    add("ds-send-dim-tx", checked_send("ds-send-dim-tx", STICK_POWER="usb", STICK_USB_MV="4500", STICK_TX_STRETCH_CYCLES="-45", STICK_IR_PATH="nominal", STICK_SEED="1"), priority=60)
    add("ds-send-stretched-tx", checked_send("ds-send-stretched-tx", STICK_TX_STRETCH_CYCLES="150", STICK_IR_PATH="weak", STICK_SEED="1"), priority=60)
    add("low-boost-battery-send", checked_send("low-boost-battery-send", STICK_POWER="battery", STICK_BOOST_MV="4600", STICK_IR_PATH="weak", STICK_SEED="1"), priority=60)
    add("usb-poll-during-ir", checked_send("usb-poll-during-ir", STICK_USB_POLL_DURING_IR="1", STICK_IR_PATH="weak", STICK_SEED="1"), priority=60)
    add("high-trip-send", checked_send("high-trip-send", STICK_IR_PATH="high-trip", STICK_SELF_ECHO="1", STICK_FAST_REPLY="1", STICK_SEED="1"), priority=59)
    add("sun-contact-high-trip", checked_send("sun-contact-high-trip", STICK_IR_PATH="high-trip", STICK_AMBIENT_UA="180", STICK_SIGNAL_UA="80", STICK_CONTACT_OHM="400", STICK_SELF_ECHO="1", STICK_CACHE_TIMING="1", STICK_SEED="2"), priority=59)
    add("loose-header-contact", checked_send("loose-header-contact", STICK_CONTACT_OHM="400", STICK_IR_PATH="bright", STICK_SELF_ECHO="1", STICK_SEED="1"), priority=59)
    add("lost-commit-reply", checked_send("lost-commit-reply", STICK_LOSE_COMMIT_REPLY="1", STICK_IR_PATH="slow-pad", STICK_FAST_REPLY="1"), priority=58)
    add("usb-insertion", checked_send("usb-insertion", STICK_PLUG_ON_SEND="1", STICK_POWER="battery", STICK_IR_PATH="bright"), priority=58)
    add("unplugged-send", checked_send("unplugged-send", STICK_UNPLUG_ON_SEND="1"), priority=55)
    add("cut-during-upload", faulted("cut-during-upload", {"STICK_TEAR_COMMIT": "upload"}), priority=55)
    add("corrupted-send", faulted("corrupted-send", {"STICK_DROP_PULSE_IN_REPLY": "30"}), priority=55)
    add("hgss-reject", lambda: previous_save(boot("hgss-reject", "reject", args.empty, STICK_PEER_EEPROM=str(args.empty), STICK_IR_PATH="weak")[0]), priority=52)
    add("diode-short-reject", faulted("diode-short-reject", {"STICK_DIODE_FAULT": "short", "STICK_IR_PATH": "daylight"}), priority=45)
    add("diode-reversed-reject", faulted("diode-reversed-reject", {"STICK_DIODE_FAULT": "reversed", "STICK_IR_PATH": "bright"}), priority=45)
    add("diode-reversed-room-reject", faulted("diode-reversed-room-reject", {"STICK_DIODE_FAULT": "reversed", "STICK_IR_PATH": "nominal"}), priority=45)
    add("diode-5v-miswire-reject", faulted("diode-5v-miswire-reject", {"STICK_DIODE_FAULT": "short-5v", "STICK_POWER": "battery"}), priority=45)
    add("stop-invariance", stop_invariance, priority=40)
    add("first-boot", first_boot, priority=40)
    add("second-identity", second_identity, priority=40)
    add("imported-identity", imported_identity, priority=40)
    add("clock", run_clock, priority=40)
    if args.pair:
        add("pair", run_pair_trace, priority=70)

    # Stick-to-Stick peers, the heaviest jobs, start as soon as `send` completes.
    add("peers", peers(compact=False), deps=("send",), priority=92)
    add("peers-hard", peers("peers-hard", STICK_IR_PATH="bright", STICK_IR_PATH_B="weak",
                            STICK_SEED="1", STICK_SELF_ECHO="1", STICK_CACHE_TIMING="1", STICK_PEER_STAGGER_MS="27"), deps=("send",), priority=92)
    add("peers-weak-weak", peers("peers-weak-weak", STICK_IR_PATH="weak", STICK_IR_PATH_B="weak",
                                 STICK_SEED="2", STICK_SELF_ECHO="1", STICK_CACHE_TIMING="1", STICK_PEER_STAGGER_MS="13"), deps=("send",), priority=92)
    add("peers-bright-daylight", peers("peers-bright-daylight", STICK_IR_PATH="bright", STICK_IR_PATH_B="daylight",
                                       STICK_SEED="3", STICK_SELF_ECHO="1", STICK_CACHE_TIMING="1", STICK_PEER_STAGGER_MS="61"), deps=("send",), priority=92)
    add("peers-battery-bright", peers("peers-battery-bright", STICK_POWER="battery", STICK_IR_PATH="bright", STICK_IR_PATH_B="bright",
                                      STICK_SEED="5", STICK_SELF_ECHO="1", STICK_CACHE_TIMING="1", STICK_PEER_STAGGER_MS="37"), deps=("send",), priority=92)
    add("peers-asym-skew-trip", peers("peers-asym-skew-trip", STICK_POWER="battery",
                                      STICK_IR_PATH="high-trip", STICK_IR_PATH_B="slow-pad-low-trip",
                                      STICK_CLOCK_SKEW_PPM="8700", STICK_CLOCK_SKEW_PPM_B="-8700",
                                      STICK_TX_STRETCH_CYCLES="110", STICK_TX_STRETCH_CYCLES_B="-20",
                                      STICK_SEED="6", STICK_SELF_ECHO="1", STICK_CACHE_TIMING="1", STICK_PEER_STAGGER_MS="53"), deps=("send",), priority=92)
    add("peers-lamp-room", peers("peers-lamp-room", STICK_IR_PATH="lamp-room", STICK_IR_PATH_B="weak-low-trip",
                                STICK_SEED="7", STICK_SELF_ECHO="1", STICK_CACHE_TIMING="1", STICK_PEER_STAGGER_MS="29"), deps=("send",), priority=92)
    add("peers-stretch", peers("peers-stretch", STICK_IR_PATH="slow-pad", STICK_IR_PATH_B="wide-pad",
                               STICK_SEED="1", STICK_TX_STRETCH_CYCLES="120", STICK_PEER_STAGGER_MS="44"), deps=("send",), priority=91)
    add("peers-usb-poll", peers("peers-usb-poll", STICK_IR_PATH="weak", STICK_IR_PATH_B="slow-pad",
                                STICK_USB_POLL_DURING_IR="1", STICK_SEED="4", STICK_PEER_STAGGER_MS="19"), deps=("send",), priority=91)
    add("peers-cloned-seed", peers("peers-cloned-seed", same_seed=True, STICK_IR_PATH="nominal", STICK_SEED="1"), deps=("send",), priority=91)
    add("peers-stagger-asym", peers("peers-stagger-asym", STICK_POWER="battery",
                                    STICK_IR_PATH="high-trip", STICK_IR_PATH_B="weak-low-trip",
                                    STICK_SEED="8", STICK_SELF_ECHO="1", STICK_CACHE_TIMING="1",
                                    STICK_PEER_STAGGER_MS="750"), deps=("send",), priority=92)

    add("retail-peer", retail_peer(), deps=("send",), priority=84)
    # A walker running the unmodified upstream protocol and EEPROM driver.
    add("upstream-peer", retail_peer("upstream-peer", STICK_UPSTREAM_PEER="1"), deps=("send",), priority=84)
    add("retail-peer-droop-ack-drop", retail_peer("retail-peer-droop-ack-drop", path="slow-pad",
                                                  STICK_DROP_IR_ACK="1", STICK_CR2032_DROOP="0.35",
                                                  STICK_CLOCK_SKEW_PPM="8700", STICK_RETAIL_RESPONDER="1",
                                                  STICK_SEED="2"), deps=("send",), priority=85)
    add("retail-peer-bright", retail_peer("retail-peer-bright", path="bright", STICK_RETAIL_SYMMETRIC="1"), deps=("send",), priority=84)
    add("retail-peer-daylight", retail_peer("retail-peer-daylight", path="daylight", STICK_RETAIL_SYMMETRIC="1"), deps=("send",), priority=84)
    add("retail-peer-slow-pad", retail_peer("retail-peer-slow-pad", path="slow-pad", STICK_INTER_BYTE_GAP_US="20",
                                            STICK_RETAIL_SYMMETRIC="1"), deps=("send",), priority=84)
    add("retail-peer-neg-skew", retail_peer("retail-peer-neg-skew", path="high-trip", STICK_CLOCK_SKEW_PPM="-8700",
                                            STICK_RETAIL_SYMMETRIC="1"), deps=("send",), priority=84)
    add("retail-peer-slow-low-trip", retail_peer("retail-peer-slow-low-trip", path="slow-pad-low-trip", STICK_POWER="battery",
                                                 STICK_RETAIL_SYMMETRIC="1"), deps=("send",), priority=84)
    add("retail-peer-lamp-room", retail_peer("retail-peer-lamp-room", path="lamp-room", STICK_RETAIL_SYMMETRIC="1"), deps=("send",), priority=84)
    add("retail-peer-collision", retail_peer("retail-peer-collision", path="weak-low-trip", STICK_RETAIL_SYMMETRIC="1",
                                             STICK_FORCE_COLLISION="1"), deps=("send",), priority=84)
    add("retail-peer-weak-droop", retail_peer("retail-peer-weak-droop", path="weak",
                                              STICK_CR2032_DROOP="0.30", STICK_RETAIL_SYMMETRIC="1",
                                              STICK_SEED="3"), deps=("send",), priority=84)
    add("retail-peer-stretched", retail_peer("retail-peer-stretched", STICK_TX_STRETCH_CYCLES="115"), deps=("send",), priority=84)
    add("retail-peer-heavy-stretch", retail_peer("retail-peer-heavy-stretch", STICK_TX_STRETCH_CYCLES="195"), deps=("send",), priority=84)
    add("retail-peer-slow-eeprom", retail_peer("retail-peer-slow-eeprom", STICK_SLOW_PEER_EEPROM="1"), deps=("send",), priority=84)
    add("retail-peer-initiator", retail_peer("retail-peer-initiator", STICK_RETAIL_RESPONDER="1", STICK_APPROACH_MS="400",
                                             STICK_TX_STRETCH_CYCLES="115"), deps=("send",), priority=85)
    add("retail-peer-responder-overload", retail_peer("retail-peer-responder-overload", path="bright", STICK_RETAIL_RESPONDER="1",
                                                      STICK_APPROACH_MS="350", STICK_TX_STRETCH_CYCLES="145"), deps=("send",), priority=85)

    add("gameplay", gameplay, deps=("send",), priority=80)
    add("pocket-walk", pocket_walk, deps=("send",), priority=78)
    add("gift-and-reset", gift_and_reset, deps=("send",), priority=76)
    add("retry", checked_send("retry", seed=output / "cut-during-publication/flash.bin", STICK_IR_PATH="wide-pad"),
        deps=("cut-during-publication",), priority=56)
    add("muted-input", muted_input, deps=("send",), priority=35)
    add("depleted", depleted, deps=("send",), priority=35)
    for name in ("management", "connect-noise", "wake-audio", "controls-and-settings",
                 "settings-focus", "stationary", "sleep-wake", "low-battery-audio",
                 "sound-and-colors"):
        add(name, plain(name), deps=("send",), priority=30)
    for name in ("power-recovery", "watchdog-loop", "usb-recovery"):
        add(name, recovered(name), deps=("send",), priority=32)

    if args.filter:
        selected = {name for name in tasks if any(fnmatch(name, pat) for pat in args.filter)}
        if not selected:
            raise ValueError(f"No journeys matched --filter {args.filter}")
        queue = list(selected)
        while queue:
            cur = queue.pop()
            for dep in tasks[cur][1]:
                if dep not in selected:
                    selected.add(dep)
                    queue.append(dep)
        tasks = {name: tasks[name] for name in selected}

    def metric_values(path, key):
        if not path.is_file():
            return None
        match = re.search(rf"(?:^|\s){re.escape(key)}=(\[[^\]]*\]|\S+)", path.read_text())
        if not match:
            return None
        raw = match.group(1)
        if raw.startswith("["):
            return [int(value.strip()) / 1000 for value in raw.strip("[]").split(",") if value.strip()]
        return int(raw) / 1000

    def telemetry(name):
        peer_file = output / name / "peers.txt"
        optical_file = output / name / "optical.txt"
        parts = []
        if peer_file.is_file():
            sim = metric_values(peer_file, "sim_ms")
            ir = metric_values(peer_file, "ir_ms")
            if sim:
                parts.append(f"sim={max(sim):.2f}s")
            if ir:
                parts.append("ir=" + "+".join(f"{value:.2f}" for value in ir) + "s")
        elif optical_file.is_file():
            sim = metric_values(optical_file, "sim_ms")
            ir = metric_values(optical_file, "ir_ms")
            if sim is not None:
                parts.append(f"sim={sim:.2f}s")
            if ir is not None:
                parts.append(f"ir={ir:.2f}s")
        return " " + " ".join(parts) if parts else ""

    started = time.monotonic()
    pending = set(tasks)
    done = set()
    failed = {}
    skipped = []
    running = {}
    with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        while pending or running:
            for name in sorted(pending):
                blockers = [dep for dep in tasks[name][1] if dep in failed or dep in skipped]
                if blockers:
                    pending.remove(name)
                    skipped.append(name)
                    print(f"SKIP {name} (failed dep: {', '.join(blockers)})", flush=True)
            ready_tasks = sorted(
                (name for name in pending if all(d in done for d in tasks[name][1])),
                key=lambda n: (-tasks[n][0], n),
            )
            while ready_tasks and len(running) < max(1, args.jobs):
                name = ready_tasks.pop(0)
                pending.remove(name)
                fut = pool.submit(tasks[name][2])
                running[fut] = (name, time.monotonic())
            if not running:
                if pending:
                    raise RuntimeError(f"DAG deadlocked with pending journeys: {', '.join(sorted(pending))}")
                break
            finished, _ = wait(running, return_when=FIRST_COMPLETED)
            for fut in finished:
                name, task_started = running.pop(fut)
                wall = time.monotonic() - task_started
                try:
                    results[name] = fut.result()
                except Exception as error:
                    summary = str(error) or type(error).__name__
                    failed[name] = summary
                    print(f"FAIL {name} ({wall:.1f}s): {summary}", flush=True)
                else:
                    done.add(name)
                    print(f"PASS {name} ({wall:.1f}s){telemetry(name)}", flush=True)

    if "first-boot" in done and "second-identity" in done:
        if results["second-identity"] == results["first-boot"]:
            message = "first-boot and second-identity produced the same walker identity"
            failed["identity-check"] = message
            print(f"FAIL identity-check: {message}", flush=True)

    total_wall = time.monotonic() - started
    print(f"Summary ({total_wall:.1f}s): {len(done)} passed, {len(failed)} failed, {len(skipped)} skipped", flush=True)
    if failed:
        print("Failed journeys:", flush=True)
        for name, error in failed.items():
            print(f"  {name}: {error}", flush=True)
        sys.exit(1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rom", type=Path, help="ESP32-S3 mask ROM ELF")
    parser.add_argument("firmware", type=Path, help="directory holding the built Stick firmware")
    parser.add_argument("empty", type=Path, help="registered, empty Pokéwalker EEPROM dump")
    parser.add_argument("course", type=Path, help="original-format EEPROM dump holding the Pokémon to send")
    parser.add_argument("--pair", type=Path, nargs=3, metavar=("BEFORE", "TRACE", "PREDICTED"))
    parser.add_argument("--timing", choices=("typical", "maximum"), default="typical",
                        help="GD25Q64E program and erase timing profile")
    parser.add_argument("--output", type=Path, help="keep screenshots and output here")
    parser.add_argument("--jobs", type=int, default=default_jobs(),
                        help="journeys to simulate at once (default: performance cores on macOS, otherwise CPU count)")
    parser.add_argument("--filter", action="append", default=[],
                        help="only run journeys matching this glob (plus dependencies)")
    parser.add_argument("--skip-prechecks", action="store_true",
                        help="skip check_upstream.py, infrared.py, and storage.py (for fast iteration)")
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run the journeys with Python assertions enabled")
    for name in ("rom", "firmware", "empty", "course"):
        setattr(args, name, getattr(args, name).resolve())
    from freshness import require_fresh_firmware
    require_fresh_firmware(args.firmware, args.firmware.parent.parent)
    if args.pair:
        args.pair = [path.resolve() for path in args.pair]
    if args.output:
        args.output = args.output.resolve()
        args.output.mkdir(parents=True, exist_ok=True)
        run(args, args.output)
    else:
        with TemporaryDirectory(prefix="stickwalker-") as directory:
            run(args, Path(directory))
