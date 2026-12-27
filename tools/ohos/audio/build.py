#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import os
from pathlib import Path
import platform
import runpy
import shutil
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
SOURCE = HERE.parents[2] / 'src'
SINK = SOURCE / 'audio_core/sink'
CACHE = Path(os.environ['XDG_CACHE_HOME'])
OUT = CACHE / 'eglantine-audio'
FLAGS = ['-std=c++20', '-fno-exceptions', '-I', SOURCE, '-Wall', '-Wextra', '-Wconversion']


def compile_sink(fmt):
    compiler = CACHE / 'eglantine-stdlib/bin/clang++'
    if not compiler.is_file() or not (fmt / 'fmt/ranges.h').is_file():
        raise SystemExit('Build tools/ohos/stdlib and supply the fmt include directory')
    for source in ('ohaudio_renderer', 'ohaudio_sink', 'sink_details'):
        print('Compiling', source, flush=True)
        subprocess.run([compiler, *FLAGS, '-Wno-sign-conversion', '-Wno-unused-parameter',
                        '-DARCHITECTURE_arm64=1', '-DHAVE_OHAUDIO=1', '-isystem', fmt,
                        '-c', SINK / (source + '.cpp'), '-o', OUT / (source + '.o')],
                       check=True, timeout=240)
    print('OHOS sink and registry object compilation passed (not a full audio_core link)', flush=True)


def main():
    parser = argparse.ArgumentParser(description='Native OHAudio silent renderer check')
    parser.add_argument('--fmt-include', type=Path,
                        help='Also compile sink and registry objects using the OHOS C++20 toolchain')
    args = parser.parse_args()
    if platform.system() not in ('HarmonyOS', 'OpenHarmony', 'OHOS') or platform.machine() != 'aarch64':
        parser.error('Run on an ARM64 HarmonyOS host')
    for name in ('clang++', 'llvm-objcopy', 'binary-sign-tool'):
        if not shutil.which(name):
            parser.error(f'Missing {name}; check the native LLVM and SDK tool directories in PATH')
    if OUT.is_symlink():
        parser.error('Refusing to build through a symlink')
    OUT.mkdir(exist_ok=True)
    sign = runpy.run_path(str(HERE.parent / 'build.py'))['sign']
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine-audio-') as tmp:
        temp = Path(tmp)
        build = temp / 'build'
        build.mkdir()
        probe = 'ohos_audio'
        subprocess.run(['clang++', *FLAGS, '-Werror', '-O2', '-static-libstdc++',
                        HERE / 'main.cpp', SINK / 'ohaudio_renderer.cpp', '-lohaudio',
                        '-o', build / probe], cwd=temp, check=True, timeout=180)
        sign(build / probe, OUT / probe, temp)
        subprocess.run([OUT / probe], cwd=temp, check=True, timeout=10)
    if args.fmt_include:
        compile_sink(args.fmt_include)


if __name__ == '__main__':
    main()
