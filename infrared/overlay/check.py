# /// script
# requires-python = ">=3.11"
# dependencies = ["unicorn==2.1.4", "pyelftools==0.33"]
# ///
"""Compare the cartridge model to a reassembled HGSS link worker.

The worker gets a second copy of each range from the native game. It must
issue precisely the same writes on that turn and produce the same results.
"""

import ctypes as c
import struct
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

import unicorn as uc
from assemble import BASE, ROOT, SERVICES, assemble
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_SP

sys.path.insert(0, str(ROOT / "tests"))
from host import game

STACK = 0x023FF000
RETURN = STACK + 0x200
TR = 0x02001000
DEV = TR + 104
WALK = 0x02002000
RECORD = 0x02003000
ASSETS = 0x02005000
COURSE = 0x0200E000
NAME = 0x02011000
EVENTS = 0x02011100
ZIP = 0x02012000


class Job(c.Structure):
    _fields_ = [("mode", c.c_uint), ("compressed", c.c_bool)] + [
        (k, c.c_ubyte * size)
        for k, size in [
            ("trainer", 104),
            ("resources", 0x8C50),
            ("course", 0x28BE),
            ("record", 548),
            ("device", 104),
            ("name", 42),
            ("walk", 0xD4C),
            ("events", 0x6C8),
            ("friends", 5480),
        ]
    ]


def whiten(b):
    return bytes(x ^ 0xAA for x in b)


def f32(x):
    return int.from_bytes(struct.pack("<f", x), "little")


class Worker:
    def __init__(self, code, calls, tick, job):
        self.cpu = m = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_THUMB)
        m.mem_map(0x02000000, 0x400000)
        m.mem_write(BASE, code)
        self.calls = calls
        m.hook_add(uc.UC_HOOK_CODE, self.stub, begin=SERVICES, end=max(calls))
        self.now = tick
        self.pending = []
        self.src = b""
        self.reads = 0
        self.seconds = int.from_bytes(bytes(job.trainer)[96:100], "big")
        self.mode = job.mode
        self.owner = bytes(job.trainer)[16:56]
        for addr, value in [
            (TR, job.trainer),
            (ASSETS, job.resources),
            (RECORD, job.record),
            (COURSE, job.course),
        ]:
            m.mem_write(addr, bytes(value))
        if job.compressed:
            self.call(0x5D68, ZIP)
        which, args = {
            0x32: (0x74A8, [ASSETS, COURSE, RECORD]),
            0x40: (0x7548, [NAME, WALK, EVENTS, RECORD]),
            0x52: (0x7594, [COURSE, RECORD, WALK, EVENTS]),
            0x60: (0x7620, [WALK, RECORD]),
            0x2A: (0x7484, [1]),
        }[job.mode]
        self.call(which, *args)
        self.call(0x73C8, 0x02040000, 0x1000, 15)
        self.call(0x5EB8, TR, DEV)
        self.call(0x5D68, ZIP)

    def call(self, addr, *args):
        m = self.cpu
        m.reg_write(UC_ARM_REG_SP, STACK)
        m.reg_write(UC_ARM_REG_LR, RETURN + 1)
        for i, x in enumerate(args):
            m.reg_write(UC_ARM_REG_R0 + i, x)
        m.emu_start(0x021E0001 + addr, RETURN, count=100000000)
        assert m.reg_read(UC_ARM_REG_PC) == RETURN
        return m.reg_read(UC_ARM_REG_R0)

    def stub(self, m, addr, size, context):
        name = self.calls[addr]
        a, b, c, d = [m.reg_read(UC_ARM_REG_R0 + i) for i in range(4)]
        out = 0
        if name == "MI_CpuCopy8":
            m.mem_write(b, bytes(m.mem_read(a, c)))
        elif name == "OS_GetOwnerRtcOffset":
            out = int.from_bytes(self.owner[:8], "little")
        elif name == "OS_GetLowEntropyData":
            m.mem_write(a, self.owner[8:])
        elif name == "OS_GetTick":
            out = self.now
        elif name == "RTC_ConvertDateTimeToSecond":
            out = self.seconds
        elif name == "CARD_SpiWaitReadRange":
            if self.src:
                m.mem_write(a, whiten(self.src))
            out = len(self.src)
        elif name == "CARD_SpiWaitWriteRange":
            self.pending.append(bytes(m.mem_read(a, b)))
        elif name == "_ll_udiv":
            out = (a + (b << 32)) // (c + (d << 32))
        elif name == "_f_ulltof":
            out = f32(a + (b << 32))
        elif name == "_fdiv":
            x, y = struct.unpack("<ff", struct.pack("<II", a, b))
            out = f32(x / y)
        elif name not in {
            # One iteration per SPI read. No concurrent workers. RTC
            # conversion returns the time the game supplied in the fixture.
            "OS_InitMutex",
            "OS_LockMutex",
            "OS_UnlockMutex",
            "OS_InitMessageQueue",
            "OS_CreateThread",
            "OS_WakeupThreadDirect",
            "OS_KillThread",
            "OS_Sleep",
            "CARD_SetSpiReadWaitCycles",
            "CARD_SetSpiWriteWaitCycles",
            "CARD_SpiWaitInit",
            "CARD_SpiWaitGetStatus",
            "RTC_GetDate",
            "RTC_GetTime",
        }:
            raise ValueError(f"Model the service {name} before running this worker")
        m.reg_write(UC_ARM_REG_R0, out & 0xFFFFFFFF)
        m.reg_write(UC_ARM_REG_R0 + 1, out >> 32)

    def spi(self, tick, data):
        assert not self.pending, self.pending
        self.now = tick
        self.src = data
        self.reads += 1
        # One iteration of the locked body of the worker at 7398.
        expired = self.call(0x5B98) == 1
        if expired:
            self.call(0x5E18, 2)
        return expired

    def check(self, b):
        assert self.pending, (
            hex(self.mode),
            self.reads,
            "No reply to",
            whiten(self.src)[:12].hex(),
        )
        a = self.pending.pop(0)
        if a != b:
            print(
                f"Mode {self.mode:02x}, #{self.reads}, after {whiten(self.src)[:12].hex()}. ARM {len(a)} {whiten(a)[:12].hex()}, C {len(b)} {whiten(b)[:12].hex()}"
            )
            raise ValueError(
                [(i, x ^ 170, y ^ 170) for i, (x, y) in enumerate(zip(a, b)) if x != y][
                    :12
                ]
            )

    def end(self, result, job):
        assert not self.pending
        arm = int.from_bytes(self.cpu.mem_read(0x021FFAA4 + 20, 4), "little")
        assert arm == result, (arm, result)
        print(f"  {job.mode:02x} {self.reads:3} inbound ranges, result {arm}")
        if job.mode == 0x2A:
            return
        self.compare("status", DEV, job.device, [(100, 4)])
        if arm != 15:
            return
        if job.mode in (0x32, 0x52):
            self.compare("own record", RECORD, job.record)
        if job.mode == 0x32:
            return
        # 61C4 converts the H8 clock, Watts and seven daily counters to
        # DS order, then time, hour and day counters in all 24 diary slots.
        fields = [(0, 4), (4, 4), (10, 2)] + [(112 + 4 * i, 4) for i in range(7)]
        for i in range(24):
            base = 140 + i * 136
            fields += [
                (base + off, n)
                for off, n in [(0, 4), (120, 2), (122, 2), (124, 4), (128, 4)]
            ]
        self.compare("walk", WALK, job.walk, fields)
        if job.mode != 0x52:
            self.compare("friends", RECORD + len(job.record), job.friends)
        if job.mode != 0x60:
            self.compare("events", EVENTS, job.events)
        if job.mode == 0x40:
            self.compare("name", NAME, job.name)

    def compare(self, label, addr, wire, fields=()):
        expected = bytearray(wire)
        for i, n in fields:
            expected[i : i + n] = expected[i : i + n][::-1]
        actual = self.cpu.mem_read(addr, len(expected))
        if expected != actual:
            raise ValueError(
                label,
                [(i, x, y) for i, (x, y) in enumerate(zip(expected, actual)) if x != y][
                    :12
                ],
            )


Verify = c.CFUNCTYPE(c.c_bool, c.c_uint, c.c_uint64, c.c_void_p, c.c_uint)


def check_search(code, calls):
    # Keep the same foreground, worker and SPI buffers open. A lost FA
    # leaves the cartridge waiting for F8. A second FC refreshes the
    # pending timer, but only an expiry makes another FA available.
    w = Worker(code, calls, 0, Job(mode=0x32))
    probe = whiten(b"\xfc")
    assert not w.spi(60000, b"") and not w.pending
    assert not w.spi(62000, probe)
    reply = w.pending.pop()
    assert whiten(reply)[:2] == b"\xfa\x01"
    assert not w.spi(90000, b"\x57")
    assert not w.spi(114365, probe) and not w.pending
    assert not w.spi(114365 + 52365, b"\x00\x00")
    assert w.spi(114365 + 52366, b"") and not w.pending
    pending_result = w.call(0x76A8)
    assert pending_result == 1, "Keep looking when the response went unheard"
    assert not w.call(0x7668)
    assert not w.spi(170000, probe)
    assert w.pending.pop() == reply, "Allow another probe after pending expiry"
    # An intact ACK with token zero. Linking is what makes loss visible
    # to the operation on screen.
    assert not w.spi(174000, whiten(bytes.fromhex("f8 02 04 f8 00 00 00 00")))
    assert whiten(w.pending.pop())[:2] == b"\x20\x01"
    assert w.call(0x7668) == 1
    w.call(0x76A8)
    assert w.spi(174000 + 52366, b"\x57") and not w.pending
    linked_result = w.call(0x76A8)
    assert linked_result == 2, "Report a timeout after establishing the link"
    print(f"HGSS search, same worker. Pending expiry {pending_result}, linked expiry {linked_result}")


def check(tree):
    code, calls = assemble(tree)
    check_search(code, calls)
    game(tree, ["-O2"])
    subprocess.run(
        [
            "cc",
            "-std=c11",
            "-O2",
            "-Iinfrared/peers",
            "-Iinfrared/bench",
            "-fPIC",
            "-shared",
            "infrared/overlay/compare.c",
            "infrared/bench/console_data.c",
            "infrared/bench/outcome.c",
            "infrared/peers/hgss.c",
            "-o",
            tree / "check.so",
        ],
        check=True,
        cwd=ROOT,
    )
    g = c.CDLL(str(tree / "game.so"))
    adapter = c.CDLL(str(tree / "check.so"))
    run = adapter.compare
    run.argtypes = [c.c_void_p, Verify, c.c_uint, c.c_bool]
    run.restype = c.c_bool
    error = None
    worker = None

    @Verify
    def observer(event, tick, raw, n):
        nonlocal worker, error
        if error:
            return False
        try:
            if event in (0, 3):
                assert n == c.sizeof(Job), (n, c.sizeof(Job))
                job = Job.from_address(raw)
                if event == 0:
                    worker = Worker(code, calls, tick, job)
                else:
                    worker.end(tick, job)
            elif event == 1:
                worker.spi(tick, c.string_at(raw, n))
            else:
                worker.check(c.string_at(raw, n))
            return True
        # ctypes would print the traceback and give the caller an undefined
        # result. Reraise on the Python side after the C harness unwinds.
        except Exception as e:  # noqa: BLE001
            error = e
            return False

    for seed in (0x5317EAC3, 0x12AB90):
        for compressed in (False, True):
            print(
                "HeartGold" if seed & 1 else "SoulSilver",
                "with scratch" if compressed else "fresh",
            )
            ok = run(
                c.addressof(c.c_char.in_dll(g, "game")), observer, seed, compressed
            )
            if error:
                raise error
            assert ok


if __name__ == "__main__":
    if not __debug__:
        sys.exit("Run without -O so all comparisons are active.")
    with TemporaryDirectory() as tmp:
        check(Path(tmp))
