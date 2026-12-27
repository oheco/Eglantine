#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess
import tarfile
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
INPUT = ROOT / 'tpr' / 'ohos'


def run(*args, **kwargs):
    print('+', shlex.join(map(str, args)), flush=True)
    subprocess.run(args, check=True, **kwargs)


def digest(path, algorithm='sha256'):
    with path.open('rb') as src:
        return hashlib.file_digest(src, algorithm).hexdigest()


def prepare(work):
    lock = INPUT / 'sources.json'
    upstream = json.loads((ROOT / 'cpmfile.json').read_text())
    deps = json.loads(lock.read_text())
    version = hashlib.sha256(lock.read_bytes())
    for name, spec in deps.items():
        archive = INPUT / spec['archive']
        if digest(archive) != spec['sha256'] or digest(archive, 'sha512') != upstream[name]['hash']:
            raise SystemExit(f'Source integrity failure: {archive}')
        if 'patch' in spec:
            version.update((INPUT / spec['patch']).read_bytes())
    src = work / ('src-' + version.hexdigest()[:16])
    src.mkdir(exist_ok=True)
    for spec in deps.values():
        notice = src / spec['notice']
        stamp = src / (spec['archive'] + '.ready')
        if not stamp.exists():
            with tarfile.open(INPUT / spec['archive'], 'r|*') as tar:
                tar.extractall(src, filter='data')
            if 'patch' in spec:
                run('patch', '-p1', '-i', INPUT / spec['patch'], cwd=notice.parent)
            stamp.touch()
        if not notice.is_file():
            raise SystemExit(f'Missing dependency license: {notice}')
    return src


def sign(binary, output, temp):
    unsigned = temp / (binary.name + '.unsigned')
    run('llvm-objcopy', '--remove-section=.codesign', binary, unsigned)
    signed = temp / binary.name
    run('binary-sign-tool', 'sign', '-inFile', unsigned, '-outFile', signed, '-selfSign', '1')
    run('binary-sign-tool', 'display-sign', '-inFile', signed)
    signed.chmod(0o700)
    if output.name != binary.name or output.is_symlink() or output.parent.is_symlink():
        raise SystemExit(f'Unexpected signed output: {output}')
    signed.replace(output)
    print('SHA256', digest(output), output, flush=True)


def main():
    parser = argparse.ArgumentParser(description='Native offline Eglantine tests on HarmonyOS')
    parser.add_argument('-j', '--jobs', type=int, default=4, choices=range(1, 15))
    parser.add_argument('--name', default='eglantine-1.1.0-ohos')
    parser.add_argument('--probes-only', action='store_true')
    parser.add_argument('--shaders', action='store_true', help='Dispatch upstream NVN compute shaders')
    args = parser.parse_args()
    if not args.name.startswith('eglantine-') or Path(args.name).name != args.name:
        parser.error('Use a cache name starting with eglantine- without path separators')
    if platform.system() not in ('HarmonyOS', 'OpenHarmony', 'OHOS') or platform.machine() != 'aarch64':
        parser.error('Run on an ARM64 HarmonyOS host')
    for exe in ('ninja', 'cmake', 'clang', 'clang++', 'llvm-ar', 'llvm-ranlib', 'llvm-objcopy',
                'patch', 'binary-sign-tool'):
        if not shutil.which(exe):
            parser.error(f'Missing {exe}; check the native LLVM and SDK tool directories in PATH')
    cache = Path(os.environ['XDG_CACHE_HOME'])
    shaders = cache / 'eglantine-shaders/build/host_shaders/include'
    if args.shaders and not (shaders / 'video_core/host_shaders/nvn_wb_merge_comp_spv.h').is_file():
        parser.error('Generate shader headers first: python3 -I tools/ohos/shaders/build.py')
    work = cache / args.name
    work.mkdir(parents=True, exist_ok=True)
    build = work / 'build'
    out = work / 'bin'
    out.mkdir(exist_ok=True)
    src = prepare(work)
    run('cmake', '-S', HERE, '-B', build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
        '-DCMAKE_C_COMPILER=clang', '-DCMAKE_CXX_COMPILER=clang++', '-DCMAKE_ASM_COMPILER=clang',
         '-DCMAKE_AR=' + shutil.which('llvm-ar'), '-DCMAKE_RANLIB=' + shutil.which('llvm-ranlib'),
         '-DOHOS_SHADER_INCLUDE=' + (str(shaders) if args.shaders else ''),
         '-DOHOS_DEPS=' + str(src))
    targets = ['ohos_cpu', 'ohos_gpu']
    if not args.probes_only:
        targets.extend(['ohos_presenter', 'ohos_core_tests'])
    run('cmake', '--build', build, '-j', str(args.jobs), '--target', 'ohos_wsi', *targets)
    with tempfile.TemporaryDirectory(prefix='eglantine-', dir=os.environ['TMPDIR']) as private:
        temp = Path(private)
        if not args.probes_only:
            library = 'libeglantine_presenter.so'
            sign(build / library, out / library, temp)
            guest = build / 'clock.nro'
            image = guest.read_bytes()
            if (len(image) != 0x3000 or image[8:20] != b'HOMEBREWNRO0' or
                    int.from_bytes(image[24:28], 'little') != len(image)):
                raise SystemExit('Invalid clock NRO image')
            shutil.copyfile(guest, out / guest.name)
            print('SHA256', digest(guest), out / guest.name, flush=True)
        for target in targets:
            binary = out / target
            sign(build / target, binary, temp)
            run(binary, cwd=temp, timeout=90)
            if target == 'ohos_presenter':
                run(binary, '--surface', cwd=temp, timeout=30)
                run(binary, '--pixels', cwd=temp, timeout=30)


if __name__ == '__main__':
    main()
