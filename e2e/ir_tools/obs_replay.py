#!/usr/bin/env python3
"""Replay a journey's STICK_OBS_LOG through the current decoder, turn by turn,
and compare the packets with what the peer sent.

    SIM_STOP_US=100 STICK_OBS_LOG=/tmp/x.obs python3 e2e/journeys.py ... --filter NAME
    python3 e2e/ir_tools/obs_replay.py /tmp/x.obs [OUTPUT/NAME/reply.txt] [--dump DIR]

FILE.state holds the decoder's state whenever a receive turn starts (the driver
rearms the decoder after each transmission) and every millisecond. Each turn
replays from its first state through the readings copied before the next turn's,
so a turn's bytes are the firmware's own, then whatever the next transmission's
echo makes of the readings the driver discards. With reply.txt (the peer's
packets, one hex line each after its cycle), each turn's bytes are checked
against the next packet the peer sent that starts with the same two bytes, and
the first that differs is named with its turn, so `--dump DIR` can write that turn as an IR_DUMP file for
`e2e/ir_replay.py --trace`. With SIM_STOP_US=100 a turn's state lands within
0.1 ms of its rearm, before the peer's reply arrives.
"""
import argparse
import bisect
import os
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import ir_replay  # noqa: E402

HEAD = 8 + 4 + 4 + 4
STATE = 4096


def load(path):
    raw = open(path, "rb").read()
    copies = [struct.unpack_from("<Q", raw, 20 * k)[0] for k in range(len(raw) // 20)]
    st = open(path + ".state", "rb").read()
    rec = HEAD + STATE
    states = []
    for i in range(0, len(st) - rec + 1, rec):
        cyc, rc, wr, turn = struct.unpack_from("<QIII", st, i)
        states.append((cyc, rc, wr, turn, st[i + HEAD:i + rec]))
    return raw, copies, states


def turns(copies, states):
    """(first state, first record, end record) of each receive turn."""
    firsts = []
    for s in states:
        if s[2] and (not firsts or s[3] != firsts[-1][3]):
            firsts.append(s)
    out = []
    for n, s in enumerate(firsts):
        last = bisect.bisect_right(copies, s[0])
        start = last - (s[2] - s[1])
        end = bisect.bisect_right(copies, firsts[n + 1][0]) if n + 1 < len(firsts) else len(copies)
        out.append((s, start, end))
    return out


def write_dump(path, raw, state, spans, size):
    """An IR_DUMP from a decoder state and record spans, rearming between spans."""
    with open(path, "w") as f:
        f.write("C blocks=0 probe_dur=0 probe_flt=0\nT 0\n00\nV 0 0\nI " + state[:size].hex() + "\n")
        for n, (start, end) in enumerate(spans):
            if n:
                f.write("A\n")
            for i, k in enumerate(range(max(start, 0), end)):
                e, dur, flags, gap, fb, fc = struct.unpack_from("<IHBBHH", raw, 20 * k + 8)
                f.write(f"O {e} {dur} {fc} {gap} {flags} {fb}\n")
                if i % 64 == 63:
                    f.write("D 0\n")
            f.write("D 0\n")


def state_size():
    out = os.path.join(ir_replay.OUT, "decoder_size")
    src = out + ".c"
    os.makedirs(ir_replay.OUT, exist_ok=True)
    with open(src, "w") as f:
        f.write('#include "infrared_decoder.h"\n#include <stdio.h>\n'
                'int main(void){printf("%zu\\n",sizeof(InfraredDecoder));return 0;}\n')
    subprocess.run([os.environ.get("CC", "cc"), "-I", ir_replay.IR, "-I",
                    os.path.join(ir_replay.ROOT, "pokewalker", "include"), "-DCALIBRATION_SAMPLES=4096u",
                    "-o", out, src], check=True)
    return int(subprocess.run([out], capture_output=True, text=True, check=True).stdout)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("obs")
    ap.add_argument("reply", nargs="?")
    ap.add_argument("--continuous", action="store_true",
                    help="replay the whole session from the first turn's state, rearming at each turn")
    ap.add_argument("--from", dest="first", type=int, metavar="TURN",
                    help="continuous: start at this receive turn (default the second logged: the first "
                         "is logged as the receiver opens, before the driver measures the noise)")
    ap.add_argument("--dump", metavar="DIR", help="write the first failing turn (or, continuous, the session through it)")
    a = ap.parse_args()
    raw, copies, states = load(a.obs)
    size = state_size()
    binary = ir_replay.build()
    tmp = a.obs + ".turn.txt"
    all_turns = turns(copies, states)
    while len(all_turns) > 1 and all_turns[0][0][3] > all_turns[1][0][3]:
        all_turns.pop(0)  # a state logged before the receiver opened
    if a.continuous:
        first = a.first if a.first is not None else all_turns[min(1, len(all_turns) - 1)][0][3]
        all_turns = [t for t in all_turns if t[0][3] >= first]
        spans = [(t[1], all_turns[n + 1][1] if n + 1 < len(all_turns) else t[2]) for n, t in enumerate(all_turns)]
        write_dump(tmp, raw, all_turns[0][0][4], spans, size)
        per_turn = [[]]
        for l in ir_replay.run(binary, tmp).splitlines():
            if l == "TURN":
                per_turn.append([])
            elif l.startswith("BYTE"):
                per_turn[-1].append(int(l.split()[2], 16))

        def dump_turn(n, path):
            write_dump(path, raw, all_turns[0][0][4], spans[:n + 1], size)
    else:
        per_turn = []
        for s, start, end in all_turns:
            write_dump(tmp, raw, s[4], [(start, end)], size)
            per_turn.append([int(l.split()[2], 16) for l in ir_replay.run(binary, tmp).splitlines()
                             if l.startswith("BYTE")])

        def dump_turn(n, path):
            s, start, end = all_turns[n]
            write_dump(path, raw, s[4], [(start, end)], size)
    expected = []
    if a.reply:
        for line in open(a.reply):
            parts = line.split()
            # A packet sent after the log's last record is not in it.
            if len(parts) == 2 and int(parts[0]) <= copies[-1]:
                expected.append([b ^ 0xAA for b in bytes.fromhex(parts[1])])

    def report(n):
        if a.dump:
            os.makedirs(a.dump, exist_ok=True)
            path = os.path.join(a.dump, f"turn{all_turns[n][0][3]}.txt")
            dump_turn(n, path)
            print(f"wrote {path}")

    want = matched = 0
    after = None
    for n, ((s, start, end), got) in enumerate(zip(all_turns, per_turn)):
        line = f"turn {s[3]} at {s[0]}: {len(got)} bytes {' '.join(f'{b:02x}' for b in got[:12])}"
        if not expected:
            print(line)
            continue
        # The next packet the peer sent that this turn's first two bytes match: a
        # peer repeats pings the Stick does not hear while it transmits.
        nxt = next((i for i in range(want, min(want + 40, len(expected)))
                    if len(got) >= 2 and len(expected[i]) >= 2 and got[:2] == expected[i][:2]), None)
        if nxt is None:
            continue
        exp = expected[nxt]
        k = next((i for i in range(len(exp)) if i >= len(got) or got[i] != exp[i]), None)
        if k is None:
            want = nxt + 1
            matched += 1
            after = n
            continue
        print(line)
        print(f"reply {nxt} differs at byte {k} of {len(exp)}: got {' '.join(f'{b:02x}' for b in got[max(0, k - 3):k + 3])}"
              f", sent {' '.join(f'{b:02x}' for b in exp[max(0, k - 3):k + 3])}")
        report(n)
        return 1
    if expected and want < len(expected) and after is not None and after + 1 < len(all_turns):
        s = all_turns[after + 1][0]
        print(f"reply {want} ({' '.join(f'{b:02x}' for b in expected[want][:6])}...) decodes in no turn; "
              f"the turn after the last reply that did is {s[3]} at {s[0]}")
        report(after + 1)
        return 1
    if expected:
        print(f"{matched} replies of two bytes or more decode; none differs")
    return 0


if __name__ == "__main__":
    sys.exit(main())
