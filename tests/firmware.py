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
    report = headers / 'report.html'
    subprocess.run([reader(), 'report', headers / 'report.swir', report], check=True)
    replay = [sys.executable, root / 'tools/replay.py', report]
    backoff = headers / 'backoff.html'
    subprocess.run([reader(), 'report', headers / 'backoff.swir', backoff], check=True)
    replayed = subprocess.run([*replay, backoff], text=True, capture_output=True, check=True)
    print(replayed.stdout, end='')
    assert 'Socket reproduced Ready from 132 ms before Connect.' in replayed.stdout
    assert 'Turn 2 reproduced from 16384 samples. Reader returned invalid.' in replayed.stdout
    assert 'Reader reproduced 136 reported bytes.' in replayed.stdout, (
        'Replay must compare against the reported reader result, without claiming what the peer sent.'
    )
    turns = json.loads(backoff.read_text().split('id="swir">')[1].split('</script>')[0])['turns']
    assert [t['instrument']['action'] for t in turns[::2]] == ['centered', 'retuned', 'kept']
    assert turns[2]['instrument'] == {'low': 0, 'high': 2, 'action': 'retuned'}
    assert turns[3]['instrument'] == {'pulls': [1, 0, 2], 'stride': 5, 'shift': -2, 'limit': True}, (
        'Report the physical delay limit even when the starting delay is short.'
    )
    html = report.read_text()
    data = html.split('<script type="application/json" id="swir">')[1].split('</script>')[0]
    for change, reason in [('socket', 'Socket diagnosis diverged'), ('gate', 'Calibration diverged'),
                           ('wire', 'Reader disagrees')]:
        changed = json.loads(data)
        if change == 'socket':
            changed['socket']['cycles'][1] = changed['socket']['cycles'][0]
        elif change == 'gate':
            changed['calibration'][0]['gate'][3] += 1
        else:
            changed['turns'][changed['listen'] - 1]['wire'][4] ^= 1
        report.write_text(html.replace(data, json.dumps(changed)))
        rejected = subprocess.run(replay, text=True, capture_output=True)
        assert rejected.returncode and reason in rejected.stderr, rejected.stderr
    print('Desktop export replays through the firmware and detects divergent gates and packets')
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
