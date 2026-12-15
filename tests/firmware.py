#!/usr/bin/env python3
"""Exercise native game code, controls, USB commands and flash recovery on the host."""
from pathlib import Path
from host import idf
import json
import os
import subprocess
import sys
from functools import cache
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
compiler = [os.environ.get('CC', 'cc'), '-O1', '-g', '-fsanitize=address,undefined',
            '-fno-sanitize-recover=all', '-I', 'pokewalker/include']


@cache
def reader():
    subprocess.run(['cargo', 'build', '--quiet', '--locked', '-p', 'sw-host',
                    '--example', 'device'], cwd=root, check=True)
    return root / os.environ.get('CARGO_TARGET_DIR', 'target') / 'debug/examples/device'


def decode(data):
    result = subprocess.run([reader(), 'decode', '-'], input=data, capture_output=True)
    if result.returncode:
        raise ValueError(result.stderr.decode().strip())
    return result.stdout[:65536]


def check_reports(folder):
    def export(stem):
        page = folder / f'{stem}.html'
        subprocess.run([reader(), 'report', folder / f'{stem}.swir', page], check=True)
        return page

    def embedded(page):
        return page.read_text(encoding='utf-8').partition('id="swir">')[2].partition('</script>')[0]

    report, backoff = export('report'), export('backoff')
    replay = [sys.executable, root / 'tools/replay.py']
    subprocess.run([*replay, report, folder / 'backoff.swir'], check=True)

    good = json.loads(embedded(report))
    assert good['socket']['state'] == 'Ready' and good['socket']['before_ms'] == 132
    assert len(good['turns'][good['listen'] - 1]['wire']) == 136
    resumed = json.loads(embedded(backoff))
    turns = resumed['turns']
    assert resumed['listen'] == 2 and turns[1]['kind'] == 'invalid' and len(resumed['ring']) == 16384, (
        'Retain the failed decision across silent discovery rounds so it can be replayed.'
    )
    assert [t['instrument']['action'] for t in turns if t['kind'] == 'sent'] == ['centered', 'retuned', 'kept']
    assert turns[2]['kind'] == 'idle' and turns[3]['instrument'] == {'low': 0, 'high': 2, 'action': 'retuned'}
    assert turns[4]['instrument'] == {'pulls': [1, 0, 2], 'stride': 5, 'shift': -2, 'limit': True}, (
        'Report the physical delay limit even when the starting delay is short.'
    )

    # Each decision must be recomputed. Claiming silence instead of a bad
    # burst leaves the bytes identical, so comparing only the bytes fails.
    page = folder / 'changed.html'
    for change, stage in [('socket', 'socket'), ('gate', 'calibration'),
                          ('wire', 'turn'), ('silence', 'turn')]:
        original = backoff if change == 'silence' else report
        raw = embedded(original)
        changed = json.loads(raw)
        if change == 'socket':
            changed['socket']['cycles'][1] = changed['socket']['cycles'][0]
        elif change == 'gate':
            changed['calibration'][0]['gate'][3] += 1
        elif change == 'wire':
            changed['turns'][changed['listen'] - 1]['wire'][4] ^= 1
        else:
            changed['turns'][changed['listen'] - 1]['kind'] = 'idle'
        html = original.read_text(encoding='utf-8')
        page.write_text(html.replace(raw, json.dumps(changed)), encoding='utf-8')
        rejected = subprocess.run([*replay, page], text=True, capture_output=True)
        assert rejected.returncode and stage in rejected.stderr.lower(), (
            f'Replay must identify the changed {change} at the {stage} decision. {rejected.stderr}'
        )
    print('Desktop export replays the socket, calibration and both reader outcomes')


with TemporaryDirectory(prefix='stick-firmware-') as temporary:
    headers = Path(temporary)
    native = headers / 'pw'
    subprocess.run([sys.executable, 'pokewalker/port.py', 'prepare', native], cwd=root, check=True)
    # Exercise boot and the native record layouts with the firmware sources.
    boot = headers / 'boot'
    subprocess.run([*compiler, '-ffunction-sections', '-fdata-sections',
                    '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections',
                    '-fpack-struct=2', '-fno-strict-aliasing', '-fwrapv', '-Wno-pointer-to-int-cast',
                    '-Ipokewalker/port/include', '-I', native / 'include', '-Ipokewalker/port',
                    '-Wno-int-to-pointer-cast', '-Wno-unknown-pragmas', 'tests/boot.c',
                    'pokewalker/port/drivers/boot.c', 'pokewalker/port/drivers/pw_eeprom_m95512_io.c',
                    'pokewalker/port/eeprom.c', native / 'src/globals.c',
                    native / 'src/application/pw_storage.c', native / 'src/application/pw_home.c',
                    native / 'src/application/pw_pokeradar.c',
                    native / 'src/support/lib_common.c', native / 'src/support/lib_clear.c', '-o', str(boot)],
                   cwd=root, check=True)
    subprocess.run([boot], cwd=headers, check=True)

    compiler += ['-I', str(headers), '-Imain', '-Imain/board', '-Imain/usb']
    controls = headers / 'controls'
    subprocess.run([*compiler, 'tests/controls.c', 'main/controls.c', '-o', controls], cwd=root, check=True)
    subprocess.run([controls], cwd=headers, check=True)

    for name, module in [('transmit', 'transmit'), ('receive', 'read')]:
        binary = headers / name
        subprocess.run([*compiler, f'tests/{name}.c', f'main/infrared/{module}.c', '-lm',
                        '-o', binary], cwd=root, check=True)
        subprocess.run([binary], cwd=headers, check=True)

    idf(headers)
    binary = headers / 'storage'
    subprocess.run([*compiler, 'tests/storage.c', 'tests/usb.c', 'main/usb/commands.c',
                    'main/infrared/report.c',
                    '-lz', '-o', str(binary)],
                   cwd=root, check=True)
    subprocess.run([binary], cwd=headers, check=True, timeout=120)
    check_reports(headers)
    flash = (headers / 'storage-flash.bin').read_bytes()
    actual = decode(flash)
    assert actual == (headers / 'storage-expected.bin').read_bytes()
    damaged = bytearray(flash)
    for base in (0x10000, 0xF0000):
        damaged[base + 64] ^= 1
    try:
        decode(damaged)
    except ValueError:
        pass
    else:
        raise AssertionError('Corrupt banks were exported as the original imported save')
    print('Rust diagnostic reader matches firmware recovery and rejects corrupt banks')
    for base in (0x10000, 0x11000, 0xF0000, 0xF1000):
        legacy = bytearray(b'\xff' * len(flash))
        legacy[:8] = b'nintendo'
        legacy[base + 68:base + 72] = b'SWK3'
        try:
            decode(legacy)
        except ValueError:
            pass
        else:
            raise AssertionError('Unsupported bank was exported as its stale import')
    first_save = bytearray(b'\xff' * len(flash))
    first_save[:65536] = (headers / 'storage-expected.bin').read_bytes()
    for version in range(256):
        if version != ord('6') and version & ord('6') == ord('6'):
            first_save[0x10000 + 68:0x10000 + 72] = b'SWK' + bytes([version])
            assert decode(first_save) == first_save[:65536]
