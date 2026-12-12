#!/usr/bin/env python3
"""Run the optical and byte-level peer experiments offline against the verified pw pin."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

parser = argparse.ArgumentParser(description=__doc__)
mode = parser.add_mutually_exclusive_group()
mode.add_argument('--envelope', action='store_true', help='compare port limits and required effective output')
mode.add_argument('--life', action='store_true', help='nonlinear continuous conversation controls')
mode.add_argument('--frontier', action='store_true', help='compare coverage across measurement schedules')
mode.add_argument('--conversation', action='store_true', help='continuous desktop instrument and original peers')
mode.add_argument('--turns', action='store_true', help='observe optical and serial turn boundaries')
mode.add_argument('--standard', action='store_true', help='emit the expanded original-pair trials as CSV')
mode.add_argument('--joint', action='store_true', help='compare desktop receivers in the original exchanges')
mode.add_argument('--substitute', action='store_true', help='run G5 substitutions on the ordinary peer grid')
args = parser.parse_args()

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'pokewalker'))
import port

with TemporaryDirectory(prefix='stick-peers-') as tmp:
    tree = Path(tmp)
    native = port.apply(port.verify(), port.files(port.PATCHES))
    ir = Path('src/support/ir.c')
    native.update(port.apply({ir: (port.UPSTREAM / ir).read_bytes()},
                             {Path(str(ir) + '.patch'): (root / 'tests/peers/ir.c.patch').read_bytes()}))
    port.prepare(tree, native)
    binary = tree / 'peers'
    subprocess.run([
        os.environ.get('CC', 'cc'), '-std=c11', '-g',
        *(['-O3'] if args.conversation or args.frontier or args.life or args.envelope
          else ['-O1', '-fsanitize=address,undefined']),
        '-fno-sanitize-recover=all', '-ffunction-sections', '-fdata-sections',
        '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections',
        '-fpack-struct=2', '-fno-strict-aliasing', '-fwrapv', '-Wno-pointer-to-int-cast',
        '-Wno-int-to-pointer-cast', '-Wno-unknown-pragmas', '-Ipokewalker/include',
        '-Ipokewalker/port/include', '-I', tree / 'include', '-Ipokewalker/port', '-I', tree,
        '-Iinfrared', 'infrared/light.c', 'infrared/node.c', 'tests/peers/physical.c',
        'infrared/peer.c', 'infrared/serial.c', 'infrared/stream.c', 'tests/receiver/pad.c',
        'infrared/listen.c', 'infrared/clock_fit.c', 'tests/receiver/reference.c', 'tests/peers/instrument.c',
        'tests/peers/listener.c',
        'infrared/phase.c', 'infrared/joint.c', 'tests/peers/world.c', 'tests/peers/standard.c',
        'tests/peers/walker.c', 'tests/peers/hgss.c', 'tests/peers/exchange.c',
        'pokewalker/port/drivers/pw_eeprom_m95512_io.c', 'pokewalker/port/eeprom.c',
        tree / 'src/globals.c', tree / 'src/application/pw_friend.c',
        tree / 'src/application/pw_diary.c', tree / 'src/support/lib_common.c',
        tree / 'src/support/lib_clear.c', '-lm', '-o', binary], cwd=root, check=True)
    flags = [f"--{key}" for key, enabled in vars(args).items() if enabled]
    subprocess.run([binary, *flags], cwd=tree, check=True)
