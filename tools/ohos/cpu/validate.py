#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import time


HERE = Path(__file__).resolve().parent
RUNNER = runpy.run_path(str(HERE.parent / 'core/run.py'))
EXPECTED = {'nce': 'cpu_backend=nce memory=native', 'fastmem': 'cpu_backend=dynarmic memory=fastmem',
            'pages': 'cpu_backend=dynarmic memory=pages'}


def build_guest(work, build, nx2, alignment=False):
    directory = work / ('NX2' if nx2 else 'Alignment' if alignment else 'NRO')
    directory.mkdir()
    subprocess.run([build / 'bin/ohos_metadata_test'], check=True, cwd=directory, timeout=30,
                   env=RUNNER['profile'](str(directory)))
    image = directory / 'main'
    data = bytearray(image.read_bytes())
    freq = 31250000 if nx2 else 19200000
    flags = ['-DGUEST_ALIGNMENT'] if alignment else []
    subprocess.run(['clang', '-c', '-DGUEST_FREQ=' + str(freq), *flags, HERE / 'native_test.S', '-o', 'cpu.o'],
                   cwd=work, check=True, timeout=30)
    code = subprocess.check_output(['llvm-objcopy', '-O', 'binary', '--only-section=.text', 'cpu.o', '-'],
                                   cwd=work, timeout=30)
    if not 0 < len(code) <= 0xf80 or len(data) != 0x3100 or b'OHOS-CPU-PASS' not in code:
        raise SystemExit('Unexpected CPU test layout')
    data[0x180:0x1100] = code.ljust(0xf80, b'\0')
    if nx2:
        image.write_bytes(data)
        return ['--exefs', directory]
    nro = work / ('alignment.nro' if alignment else 'cpu.nro')
    nro.write_bytes(data[0x100:])
    return ['--nro', nro]


def validate(build, mode, source, timeout, fault=None):
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine cpu ') as name:
        start = time.monotonic()
        result = subprocess.run([build / 'bin/ohos_boot_test', *source, '--cpu', mode,
                                 '--max-seconds', str(timeout)], cwd=name, timeout=timeout + 35,
                                env=RUNNER['profile'](name), stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, errors='replace')
        duration = time.monotonic() - start
        logs = [p.read_text(errors='replace') for p in Path(name).rglob('eglantine_log.txt')]
        lines = result.stdout.splitlines()
        report = '\n'.join([*logs, result.stdout])
        if fault:
            passed = (result.returncode == 19 and EXPECTED[mode] in lines and 'cpu_execution=FAIL' in lines
                      and fault in report and 'OutputDebugString: OHOS-CPU-PASS' not in report)
        else:
            passed = ('OutputDebugString: OHOS-CPU-PASS' in report and 'OutputDebugString: OHOS-CPU-FAIL' not in report
                      and EXPECTED[mode] in lines and 'homebrew_exit=normal frames=0' in lines and result.returncode == 0)
        print('cpu_fault' if fault else 'cpu_check', mode, source[0], 'status', result.returncode,
              'seconds', round(duration, 3), 'PASS' if passed else 'FAIL', source[1].name, flush=True)
        if not passed:
            print(report[-3800:])
            raise SystemExit('CPU path did not complete the guest checks')


def main():
    parser = argparse.ArgumentParser(description='Validate guest TLS, timers, SVC, page crossing and memory')
    parser.add_argument('--build-name', type=RUNNER['build_directory'], default='build')
    parser.add_argument('--cpu', choices=EXPECTED, action='append')
    parser.add_argument('--seconds', type=int, default=15, choices=range(1, 61))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine cpu source ') as name:
        for nx2 in (False, True):
            source = build_guest(Path(name), args.build_name, nx2)
            for mode in args.cpu or EXPECTED:
                if mode == 'nce' and not nx2:
                    cases = (
                        ('unmapped', '000080d2010040f9', 'NCE unmapped or protected data at 0x0'),
                        ('text-write', '000000101f0000f9', 'NCE unmapped or protected data'),
                        ('illegal', '00000000', 'signal 4, code '),
                    )
                    for label, code, diagnostic in cases:
                        fault = Path(name) / (label + '.nro')
                        image = bytearray(source[1].read_bytes())
                        patch = bytes.fromhex(code)
                        image[0x80:0x80 + len(patch)] = patch
                        fault.write_bytes(image)
                        validate(args.build_name, mode, ['--nro', fault], args.seconds, diagnostic)
                    aligned = build_guest(Path(name), args.build_name, False, alignment=True)
                    validate(args.build_name, mode, aligned, args.seconds)
                validate(args.build_name, mode, source, args.seconds)


if __name__ == '__main__':
    main()
