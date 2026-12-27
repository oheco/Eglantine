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
import sys
import tarfile
import tempfile
import time


HERE = Path(__file__).resolve().parent
INPUT = HERE.parents[2] / 'tpr/ohos/llvm'
CONFIG = json.loads((INPUT / 'inputs.json').read_text())
CACHE = Path(os.environ['XDG_CACHE_HOME'])
WORK = CACHE / 'eglantine-stdlib'
HOST = CACHE / 'blender-ohos-toolchain'
SDK = Path.home() / '.oheco/packages/command-line-tools' / CONFIG['sdk']['version'] / 'sdk/default/openharmony/native'
LOG = WORK / 'logs' / time.strftime('%Y%m%d-%H%M%S')


def run(name, *args, cwd=WORK, timeout=None):
    cmd = shlex.join(map(str, args))
    print('+', cmd, flush=True)
    path = LOG / (name + '.log')
    with path.open('w') as log:
        print(cmd, file=log, flush=True)
        result = subprocess.run(args, cwd=cwd, stdout=log, stderr=subprocess.STDOUT, timeout=timeout)
    if result.returncode:
        print(path.read_text(errors='replace')[-3500:], file=sys.stderr)
        raise SystemExit(f'Failed: {path}')
    return path


def digest(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def verify(path, expected):
    if digest(path) != expected:
        raise SystemExit(f'Invalid SHA-256: {path}')


def tree_digest(root):
    sha = hashlib.sha256()
    for path in sorted(root.rglob('*')):
        if path.is_file():
            sha.update(path.relative_to(root).as_posix().encode() + b'\0')
            sha.update(bytes.fromhex(digest(path)))
    return sha.hexdigest()


def libc_header(path):
    return (path.parts[0] in ('shared', 'src', 'hdr', 'include', 'config') and
            path.suffix in ('.h', '.inc'))


def sources(archive):
    spec = CONFIG['llvm']
    verify(archive, spec['sha256'])
    patch = INPUT / spec['patch']
    abi = INPUT / spec['abi_patch']
    source = WORK / ('src-' + spec['sha256'][:12] + '-' + digest(patch)[:12])
    top = spec['archive'].removesuffix('.tar.xz')
    root = source / top
    if not root.exists():
        print('Extracting runtime sources', flush=True)
        source.mkdir(exist_ok=True)
        selected = tuple(f'{top}/{part}/' for part in ('libcxx', 'runtimes', 'llvm/cmake', 'cmake'))
        with tempfile.TemporaryDirectory(prefix='eglantine-llvm-', dir=os.environ['TMPDIR']) as temp:
            with tarfile.open(archive, 'r:xz', stream=True) as tar:
                for entry in tar:
                    if entry.name.startswith(f'{top}/libc/') and entry.isfile():
                        if libc_header(Path(entry.name).relative_to(f'{top}/libc')):
                            tar.extract(entry, temp, filter='data')
                    elif entry.name.startswith(selected) and not entry.name.startswith(f'{top}/libcxx/test/'):
                        tar.extract(entry, temp, filter='data')
            extracted = Path(temp) / top
            run('patch', 'git', 'apply', patch, abi, cwd=extracted)
            extracted.rename(root)
    if tree_digest(root) != spec['patched_source_sha256']:
        raise SystemExit(f'Unexpected runtime changes: {root}')
    run('patch-audit', 'git', 'apply', '--reverse', '--check', patch, abi, cwd=root)
    verify(root / spec['notice'], spec['notice_sha256'])
    return root


def prepare(host, sdk):
    for path, expected in CONFIG['sdk']['files'].items():
        verify(sdk / 'llvm' / path, expected)
    for tool in ('clang++', 'ld.lld'):
        binary = host / 'bin' / tool
        version = run(tool, binary, '--version').read_text()
        if '20.1.8' not in version:
            raise SystemExit(f'Expected LLVM 20.1.8: {binary}')
        print(digest(binary), binary, flush=True)
    resource = WORK / 'resource'
    resource.mkdir(exist_ok=True)
    for part, path in [('include', host / 'lib/clang/20/include'), ('lib', sdk / 'llvm/lib/clang/15.0.4/lib')]:
        link = resource / part
        if not link.is_symlink():
            link.symlink_to(path, target_is_directory=True)
        if link.resolve(strict=True) != path.resolve(strict=True):
            raise SystemExit(f'Resource mismatch: {link}')
    for stage in ('bootstrap', 'bin'):
        directory = WORK / stage
        directory.mkdir(exist_ok=True)
        for name in ('clang', 'clang++'):
            target = directory / name
            command = [sys.executable, '-I', HERE / 'driver.py', target, host, sdk]
            compiler = [host / 'bin' / name, '--sysroot=' + str(sdk / 'sysroot'),
                        '-resource-dir=' + str(resource), '-fno-emulated-tls']
            headers = (sdk / 'llvm/include/libcxx-ohos/include/c++/v1' if stage == 'bootstrap'
                       else WORK / 'install/include/c++/v1')
            add_headers = ['-nostdinc++', '-isystem', headers] if name == 'clang++' else []
            text = f'''#!/usr/bin/sh
compile=0
skip_headers=0
for arg in "$@"; do
    case "$arg" in
        -c|-S|-E|-M|-MM|-fsyntax-only|--version|-dump*|-print*|--print*) compile=1 ;;
        -nostdinc++|-nostdinc) skip_headers=1 ;;
    esac
done
if [ "$compile" = 1 ]; then
    if [ "$skip_headers" = 1 ]; then
        exec {shlex.join(map(str, compiler))} "$@"
    fi
    exec {shlex.join(map(str, compiler + add_headers))} "$@"
fi
exec {shlex.join(map(str, command))} "$@"
'''
            if not target.is_file() or target.read_text() != text:
                target.write_text(text)
                target.chmod(0o755)


def build(src, sdk, jobs):
    bootstrap = WORK / 'bootstrap'
    out = WORK / 'build'
    prefix = WORK / 'install'
    run('configure', 'cmake', '-S', src / 'runtimes', '-B', out, '-G', 'Ninja',
        '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_INSTALL_PREFIX=' + str(prefix),
        '-DCMAKE_C_COMPILER=' + str(bootstrap / 'clang'),
        '-DCMAKE_CXX_COMPILER=' + str(bootstrap / 'clang++'),
        '-DCMAKE_ASM_COMPILER=' + str(bootstrap / 'clang'),
        '-DCMAKE_AR=' + shutil.which('llvm-ar'), '-DCMAKE_RANLIB=' + shutil.which('llvm-ranlib'),
        '-DCMAKE_MODULE_PATH=' + str(HERE.parent / 'cmake'),
        '-DCMAKE_PROJECT_Runtimes_INCLUDE=' + str(HERE / 'native.cmake'),
        '-DCMAKE_TRY_COMPILE_PLATFORM_VARIABLES=CMAKE_MODULE_PATH',
        '-DCMAKE_POSITION_INDEPENDENT_CODE=ON', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
        '-DCMAKE_CXX_SCAN_FOR_MODULES=OFF', '-DLLVM_ENABLE_RUNTIMES=libcxx',
        '-DLLVM_INCLUDE_DOCS=OFF', '-DLLVM_INCLUDE_TESTS=OFF', '-DLLVM_ENABLE_PER_TARGET_RUNTIME_DIR=OFF',
        '-DLIBCXX_ABI_VERSION=1', '-DLIBCXX_ABI_NAMESPACE=__n1',
        '-DLIBCXX_ENABLE_SHARED=OFF', '-DLIBCXX_ENABLE_STATIC=ON', '-DLIBCXX_USE_COMPILER_RT=ON',
        '-DLIBCXX_HAS_MUSL_LIBC=ON', '-DLIBCXX_HAS_PTHREAD_API=ON',
        '-DLIBCXX_CXX_ABI=system-libcxxabi',
        '-DLIBCXX_CXX_ABI_LIBRARY_PATH=' + str(sdk / 'llvm/lib/aarch64-linux-ohos'),
        '-DLIBCXX_CXX_ABI_INCLUDE_PATHS=' + str(sdk / 'llvm/include/libcxx-ohos/include/c++/v1'))
    run('build', 'cmake', '--build', out, '-j', str(jobs), '--target', 'install-cxx')
    include = prefix / 'include/c++/v1'
    for header in ('cxxabi.h', '__cxxabi_config.h'):
        sdk_header = sdk / 'llvm/include/libcxx-ohos/include/c++/v1' / header
        if not (include / header).is_file() or digest(sdk_header) != digest(include / header):
            shutil.copyfile(sdk_header, include / header)
    notice = prefix / 'share/licenses/libc++'
    notice.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src / CONFIG['llvm']['notice'], notice / 'LICENSE.TXT')


def test(sdk):
    cc, cxx = WORK / 'bin/clang', WORK / 'bin/clang++'
    flags = ['-std=c++20', '-O2', '-fPIC', '-fvisibility=hidden', '-Wall', '-Wextra', '-Werror']
    run('sdk-object', sdk / 'llvm/bin/clang++', *flags, '-c', HERE / 'sdk_peer.cpp', '-o', 'sdk.o')
    run('probe-object', cxx, *flags, '-c', HERE / 'probe.cpp', '-o', 'probe.o')
    run('main', cc, '-O2', '-c', HERE / 'main.c', '-o', 'main.o')
    run('executable', cxx, 'main.o', 'probe.o', 'sdk.o', '-o', 'probe', '-Wl,-Map=probe.map')
    run('module', cxx, '-shared', '-Wl,-z,defs,--exclude-libs,ALL', 'probe.o', 'sdk.o',
        '-Wl,-soname,libprobe.so', '-o', 'libprobe.so')
    run('shared', cc, 'main.o', '-L.', '-lprobe', '-Wl,-rpath,$ORIGIN', '-o', 'probe-shared')
    link_map = (WORK / 'probe.map').read_text()
    selected = [WORK / 'install/lib/libc++.a', sdk / 'llvm/lib/aarch64-linux-ohos/libc++abi.a',
                sdk / 'llvm/lib/aarch64-linux-ohos/libunwind.a']
    for lib in selected:
        if str(lib) + '(' not in link_map:
            raise SystemExit(f'Expected link input not found: {lib}')
    for binary in ('probe', 'libprobe.so', 'probe-shared'):
        run(binary + '-sign', 'binary-sign-tool', 'display-sign', '-inFile', binary)
        info = run(binary + '-elf', 'llvm-readelf', '-hSd', binary).read_text()
        if 'AArch64' not in info or '.codesign' not in info or 'libc++' in info:
            raise SystemExit(f'Unexpected ELF or shared runtime: {binary}')
    for name in ('probe', 'probe-shared'):
        log = run(name, WORK / name, timeout=30)
        print(log.read_text().strip())
    print(digest(selected[0]), selected[0], flush=True)


def main():
    parser = argparse.ArgumentParser(description='Build and verify native OHOS libc++ on ARM64')
    parser.add_argument('-j', '--jobs', type=int, choices=(1, 2), default=2)
    parser.add_argument('--host', type=Path, default=HOST / 'install-llvm20')
    parser.add_argument('--archive', type=Path, default=HOST / 'downloads' / CONFIG['llvm']['archive'])
    parser.add_argument('--sdk', type=Path, default=SDK)
    args = parser.parse_args()
    if platform.system() not in ('OHOS', 'HarmonyOS', 'OpenHarmony') or platform.machine() != 'aarch64':
        parser.error('This build requires a native ARM64 HarmonyOS host')
    for tool in ('cmake', 'ninja', 'llvm-ar', 'llvm-ranlib', 'llvm-readelf', 'llvm-objcopy', 'git',
                 'binary-sign-tool'):
        if not shutil.which(tool):
            parser.error(f'Missing {tool}; check LLVM and SDK tool directories in PATH')
    LOG.mkdir(parents=True)
    os.environ['PYTHONDONTWRITEBYTECODE'] = '1'
    print('Logs:', LOG, flush=True)
    host, sdk = args.host.resolve(), args.sdk.resolve()
    prepare(host, sdk)
    src = sources(args.archive.resolve())
    build(src, sdk, args.jobs)
    test(sdk)
    print('Installed:', WORK / 'install', flush=True)


if __name__ == '__main__':
    main()
