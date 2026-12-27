#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import hashlib
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
RUNNER = runpy.run_path(str(HERE / 'run.py'))


def check(source, exefs=False, null=False, expected=0, seconds=15, build_name='build'):
    args = [sys.executable, '-I', HERE / 'run.py', '--exefs' if exefs else '--nro', source,
            '--max-seconds', str(seconds), '--build-name', build_name]
    if null:
        args.append('--null')
    result = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, errors='replace', timeout=seconds + 100)
    print(source.name, 'exit', result.returncode, result.stdout, flush=True)
    if result.returncode != expected:
        raise SystemExit(f'Expected {expected}, got {result.returncode} for {source.name}')
    if expected == 2:
        if 'homebrew: ' not in result.stdout or 'homebrew_load=' in result.stdout:
            raise SystemExit('Malformed input reached the loader')
        return
    renderer = 'null' if null else 'vulkan'
    loaded = f'homebrew_load=PASS nx2={int(exefs)} renderer={renderer}'
    status = 'timeout' if expected == 124 else 'normal'
    if loaded not in result.stdout or f'homebrew_exit={status} frames=' not in result.stdout:
        raise SystemExit('Missing native guest results')


def check_capture(work, build, nro):
    output = work / 'First frame.png'
    missing = work / 'No frame.png'
    args = [sys.executable, '-I', HERE / 'run.py', '--build-name', build.name]
    result = subprocess.run([*args, '--self-test', '--capture', output], capture_output=True,
                            check=True, timeout=130)
    data = output.read_bytes()
    if (b'clock_pixels=57600 mismatches=0' not in result.stdout or
            data[:26] != bytes.fromhex('89504e470d0a1a0a0000000d4948445200000140000000b40806')):
        raise SystemExit('Unexpected 320x180 consumer capture')
    for flags in (['--capture', output], ['--null', '--capture', missing]):
        result = subprocess.run([*args, '--self-test', *flags], capture_output=True, timeout=20)
        if result.returncode != 2 or b'--capture requires' not in result.stderr:
            raise SystemExit('Invalid or existing frame path was accepted')
    result = subprocess.run([*args, '--nro', nro, '--capture', missing], capture_output=True, timeout=130)
    if (result.returncode != 15 or b'capture=NO_FRAME' not in result.stderr or missing.exists() or
            output.read_bytes() != data):
        raise SystemExit('Unexpected frame or output file change')
    print('capture=PASS pixels=57600 overwrite=REJECTED null=REJECTED no_frame=REJECTED', flush=True)


def main():
    parser = argparse.ArgumentParser(description='Exercise both homebrew entry points in fresh profiles')
    parser.add_argument('--build-name', type=RUNNER['build_directory'], default='build')
    build = parser.parse_args().build_name
    fixture = build / 'bin/ohos_metadata_test'
    if not fixture.is_file():
        parser.error('Build the guest metadata generator first')

    def run(source, **kwargs):
        check(source, build_name=build.name, **kwargs)

    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine 自制程序 ') as name:
        work = Path(name)
        directory = work / 'Example ExeFS'
        directory.mkdir()
        subprocess.run([fixture], check=True, cwd=directory,
                       env=RUNNER['profile'](str(directory)), timeout=30)
        image = directory / 'main'
        metadata = directory / 'main.npdm'
        nso = image.read_bytes()
        npdm = metadata.read_bytes()
        nro = work / 'Test guest.nro'
        nro.write_bytes(nso[0x100:])
        (work / 'main.npdm').write_bytes(npdm)
        for null in (False, True):
            run(nro, null=null)
            run(directory, exefs=True, null=null)
        check_capture(work, build, nro)
        if image.read_bytes() != nso or metadata.read_bytes() != npdm or nro.read_bytes() != nso[0x100:]:
            raise SystemExit('Source image was modified')
        print('homebrew_sha256', hashlib.sha256(nro.read_bytes()).hexdigest(), flush=True)
        damaged = work / 'Damaged.nro'
        damaged.write_bytes(nro.read_bytes()[:-1])
        run(damaged, expected=2)
        link = work / 'Linked.nro'
        link.symlink_to(nro)
        run(link, expected=2)
        run(directory / '..' / nro.name, expected=2)
        original = work / 'Original.nro'
        original.write_bytes(nso[0x100:])
        hardlink = work / 'Hard linked.nro'
        try:
            hardlink.hardlink_to(original)
        except PermissionError as error:
            print(f'hardlink=SKIP creation denied by host ({error.errno})')
            hardlink_checked = False
        else:
            run(hardlink, expected=2)
            hardlink_checked = True
        for offset, value in ((0x100, b'HEAD'), (0x28, b'\xff' * 4), (0x38, b'\xff' * 4),
                              (4, b'\xff' * 4), (0x100c, b'\x00' * 4)):
            malformed = bytearray(nso[0x100:])
            malformed[offset:offset + 4] = value
            sample = work / f'Invalid-{offset}.nro'
            sample.write_bytes(malformed)
            run(sample, expected=2)
        assets = work / 'Invalid assets.nro'
        assets.write_bytes(nso[0x100:] + b'ASET')
        run(assets, expected=2)
        other = work / 'Extra module'
        other.mkdir()
        (other / 'main').write_bytes(nso)
        (other / 'main.npdm').write_bytes(npdm)
        (other / 'sdk').write_bytes(nso)
        run(other, exefs=True, expected=2)
        bad = work / 'Truncated metadata'
        bad.mkdir()
        (bad / 'main').write_bytes(nso)
        (bad / 'main.npdm').write_bytes(npdm[:-1])
        run(bad, exefs=True, expected=2)
        (bad / 'main.npdm').write_bytes(npdm)
        compressed = bytearray(nso)
        compressed[12] = 1
        (bad / 'main').write_bytes(compressed)
        run(bad, exefs=True, expected=2)
        waiting = bytearray(nro.read_bytes())
        waiting[0x80:0x84] = bytes.fromhex('00000014')
        loop = work / 'Bounded loop.nro'
        loop.write_bytes(waiting)
        for null in (False, True):
            run(loop, null=null, expected=124, seconds=1)
        print(f'homebrew=PASS loads=4 rejected={12 + int(hardlink_checked)} timeout=2')


if __name__ == '__main__':
    main()
