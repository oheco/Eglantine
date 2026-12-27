#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import os
from pathlib import Path
import re
import runpy
import subprocess
import tempfile
import zipfile


HERE = Path(__file__).resolve().parent
OUTPUT = Path(os.environ['XDG_CACHE_HOME']) / 'eglantine-game'


def mechanics(work):
    subprocess.run(['clang', '-O2', '-std=gnu11', '-Wall', '-Wextra', '-Werror', HERE / 'check_game.c',
                    '-o', 'check.linked'], cwd=work, check=True, timeout=100)
    subprocess.run(['llvm-objcopy', '--remove-section=.codesign', 'check.linked', 'check.input'],
                   cwd=work, check=True, timeout=20)
    subprocess.run(['binary-sign-tool', 'sign', '-inFile', 'check.input', '-outFile', 'check',
                    '-selfSign', '1'], cwd=work, check=True, timeout=20)
    (work / 'check').chmod(0o700)
    subprocess.run([work / 'check'], cwd=work, check=True, timeout=15)


def boot(launcher, work, capture):
    guest = OUTPUT / 'StarTide.nro'
    mode = ['--capture', capture] if capture else ['--null']
    result = subprocess.run([launcher, '--nro', guest, '--max-seconds', '10', *mode],
                            cwd=work, env=dict(PATH=os.environ['PATH'], TMPDIR=str(work), HOME=str(work)),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=115)
    print(result.stdout, flush=True)
    match = re.search(r'homebrew_exit=timeout frames=(\d+)', result.stdout)
    if result.returncode != 124 or not match or 'homebrew_load=PASS nx2=0' not in result.stdout:
        raise SystemExit(f'Unexpected homebrew result: {result.returncode}')
    if capture:
        if int(match[1]) < 2 or not capture.is_file():
            raise SystemExit('Expected several presented frames and a PNG')
        pixels = runpy.run_path(str(HERE.parent / 'tests/check_window.py'))['pixels']
        image = pixels(capture.read_bytes(), (0, 0, 320, 180))
        for x, y, expected in ((0, 0, '192956'), (46, 66, 'fff9bf'), (224, 100, 'ffef99'),
                               (159, 146, 'ef5255')):
            start = (y * 320 + x) * 4
            sample = image[start:start + 3].hex()
            if sample != expected:
                raise SystemExit(f'Pixel {x}, {y}: {sample}, expected {expected}')
        print('Star Tide VI: PASS four actual frame colors')


def native_environment(hap, work, hd=False):
    consumer = HERE.parents[2] / 'ohos/tests/consumer.cpp'
    flags = ['-DEGLANTINE_HD_SAMPLE=1'] if hd else []
    subprocess.run(['clang++', '-std=c++17', '-fPIC', '-shared', *flags, consumer,
                    '-lace_napi.z', '-lnative_image', '-lnative_buffer', '-lnative_window',
                    '-o', 'consumer.linked'], cwd=work, check=True, timeout=100)
    subprocess.run(['llvm-objcopy', '--remove-section=.codesign', 'consumer.linked', 'consumer.so.input'],
                   cwd=work, check=True, timeout=20)
    libraries = ['libc++_shared.so', 'libeglantine_host.so', 'libeglantine_core.so',
                 'libeglantine_presenter.so']
    with zipfile.ZipFile(hap) as package:
        for library in libraries:
            (work / (library + '.input')).write_bytes(package.read('libs/arm64-v8a/' + library))
    for library in [*libraries, 'consumer.so']:
        subprocess.run(['binary-sign-tool', 'sign', '-inFile', library + '.input', '-outFile', library,
                        '-selfSign', '1'], cwd=work, check=True, timeout=60)
    return dict(PATH=os.environ['PATH'], HOME=str(work), TMPDIR=str(work), LD_LIBRARY_PATH=str(work),
                XDG_DATA_HOME=str(work / 'data'), XDG_CACHE_HOME=str(work / 'cache'),
                XDG_CONFIG_HOME=str(work / 'config'))


def input_check(hap, work):
    env = native_environment(hap, work)
    subprocess.run(['node', HERE / 'check_input.mjs', OUTPUT / 'StarTide.nro'], cwd=work,
                   env=env, check=True, timeout=95)


def main():
    parser = argparse.ArgumentParser(description='Test game rules and optionally run the guest')
    parser.add_argument('--launcher', type=Path)
    parser.add_argument('--capture', type=Path)
    parser.add_argument('--trusted-hap', type=Path)
    options = parser.parse_args()
    if options.capture and (not options.launcher or options.capture.suffix != '.png' or
                            os.path.lexists(options.capture)):
        parser.error('Supply a launcher and a new PNG path')
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='tide-logic-') as name:
        mechanics(Path(name))
    if options.launcher:
        for capture in (None, options.capture.absolute()) if options.capture else (None,):
            with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='tide-guest-') as name:
                boot(options.launcher.resolve(strict=True), Path(name), capture)
    if options.trusted_hap:
        with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='tide-input-') as name:
            input_check(options.trusted_hap, Path(name))


if __name__ == '__main__':
    main()
