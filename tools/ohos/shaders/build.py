#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import tarfile
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
INPUT = ROOT / 'tpr/ohos/glslang'
CACHE = Path(os.environ['XDG_CACHE_HOME'])
WORK = CACHE / 'eglantine-shaders'


def run(*cmd):
    print('+', *cmd, flush=True)
    subprocess.run(cmd, check=True, cwd=WORK)


def build_validator(jobs):
    spec = json.loads((INPUT / 'source.json').read_text())
    archive = INPUT / spec['archive']
    with archive.open('rb') as src:
        if hashlib.file_digest(src, 'sha256').hexdigest() != spec['sha256']:
            raise SystemExit('glslang source integrity failure')
    source = WORK / ('glslang-' + spec['revision'])
    if not source.exists():
        with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine-glsl-') as name:
            with tarfile.open(archive, 'r|*') as tar:
                tar.extractall(name, filter='data')
            (Path(name) / source.name).rename(source)
    if not (source / spec['notice']).is_file():
        raise SystemExit('Missing glslang license')
    compiler = CACHE / 'eglantine-stdlib/bin'
    build = WORK / 'tool'
    run('cmake', '-S', source, '-B', build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
        '-DCMAKE_MODULE_PATH=' + str(HERE.parent / 'cmake'),
        '-DCMAKE_TRY_COMPILE_PLATFORM_VARIABLES=CMAKE_MODULE_PATH',
        '-DCMAKE_C_COMPILER=' + str(compiler / 'clang'),
        '-DCMAKE_CXX_COMPILER=' + str(compiler / 'clang++'),
        '-DCMAKE_AR=' + shutil.which('llvm-ar'), '-DCMAKE_RANLIB=' + shutil.which('llvm-ranlib'),
        '-DCMAKE_CXX_FLAGS_RELEASE=-O1 -DNDEBUG', '-DCMAKE_CXX_SCAN_FOR_MODULES=OFF',
        '-DBUILD_EXTERNAL=OFF', '-DGLSLANG_TESTS=OFF', '-DGLSLANG_ENABLE_INSTALL=OFF',
        '-DENABLE_OPT=OFF', '-DENABLE_HLSL=OFF', '-DENABLE_PCH=OFF', '-DENABLE_GLSLANG_BINARIES=ON')
    run('cmake', '--build', build, '-j', jobs, '--target', 'glslang-standalone')
    validator = build / 'StandAlone/glslangValidator'
    run('binary-sign-tool', 'display-sign', '-inFile', validator.resolve(strict=True))
    run(validator, '--version')
    return validator


def check_spirv(path):
    words = [int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]+', path.read_text())]
    if len(words) < 6 or words[:2] != [0x07230203, 0x00010300] or not words[3] or words[4]:
        raise SystemExit(f'Bad SPIR-V 1.3 header: {path}')
    pos = 5
    entry_point = False
    while pos < len(words):
        count, opcode = divmod(words[pos], 65536)
        if not count or pos + count > len(words):
            raise SystemExit(f'Invalid instruction length at word {pos}: {path}')
        entry_point |= opcode == 15
        pos += count
    if not entry_point:
        raise SystemExit(f'No entry point: {path}')


def main():
    parser = argparse.ArgumentParser(description='Build and check Eglantine host shader headers')
    parser.add_argument('-j', type=int, default=2, choices=range(1, 9))
    args = parser.parse_args()
    if platform.system() != 'HarmonyOS' or platform.machine() != 'aarch64':
        parser.error('Native HarmonyOS ARM64 host required')
    WORK.mkdir(parents=True, exist_ok=True)
    jobs = str(args.j)
    validator = build_validator(jobs)
    project = WORK / 'project'
    project.mkdir(exist_ok=True)
    for path in (HERE / 'CMakeLists.txt', ROOT / 'externals'):
        link = project / path.name
        if not link.exists():
            link.symlink_to(path, target_is_directory=path.is_dir())
        if link.resolve() != path.resolve():
            raise SystemExit(f'Unexpected shader input: {link}')
    build = WORK / 'build'
    run('cmake', '-S', project, '-B', build, '-G', 'Ninja', '-DEGLANTINE_ROOT=' + str(ROOT),
        '-DGLSLANGVALIDATOR=' + str(validator))
    run('cmake', '--build', build, '-j', jobs, '--target', 'host_shaders')
    headers = [Path(p) for p in (build / 'headers.txt').read_text().splitlines()]
    count = 0
    for header in headers:
        if not header.is_file() or not header.stat().st_size:
            raise SystemExit(f'Missing shader output: {header}')
        if header.name.endswith('_spv.h'):
            check_spirv(header)
            count += 1
    if not count or count == len(headers):
        raise SystemExit('Expected both source and SPIR-V headers')
    print(f'host_shaders=PASS total={len(headers)} spirv={count} source={len(headers) - count}')


if __name__ == '__main__':
    main()
